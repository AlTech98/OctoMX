// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k router mode (Protocol.md 2, 9.3, 9.4, 10.3, 10.8, 11) and what a storing node holds, on this computer in
// a named test network that cannot reach the public one. Only generated data. Addresses of other sites are from
// the benchmarking range 198.18.0.0/15, which no real host uses.
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "ed3k_test_util.h"
#include "ed3k_words.h"
#include "mxhash/blake3.h"

namespace {

struct Router {
    std::unique_ptr<Node> n;
    Contact contact;
    explicit Router(int relaySlots = 16, bool closed = false, const QSet<int> &decline = {}, bool privateExempt = true)
    {
        Node::Options o;
        o.privateExempt = privateExempt;
        o.declineKinds = decline;
        o.network = kNet;
        o.agent = "router";
        o.router = true;                               // in the test network a local address is open
        o.relaySlots = relaySlots;
        o.assumeClosed = closed;
        o.storeNeedsContacts = 1;
        n = std::make_unique<Node>(Identity::generate(), o);
        auto *s = new QUdpSocket;
        if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
        n->start(s);
        contact = {n->id(), n->adopted()};
    }
};

std::unique_ptr<Node> leafNode(bool closed = false, const QHostAddress &at = QHostAddress::LocalHost,
                               std::shared_ptr<Identity> id = nullptr)
{
    Node::Options o;
    o.network = kNet;
    o.assumeClosed = closed;
    o.storeNeedsContacts = 1;
    auto n = std::make_unique<Node>(id ? id : Identity::generate(), o);
    auto *s = new QUdpSocket;
    if (!s->bind(at, 0)) {
        delete s;
        return nullptr;
    }
    n->start(s);
    return n;
}

Endpoint site(int s, int host = 1) { return Endpoint::parse(QString("198.18.%1.%2:4680").arg(s).arg(host)); }

// a keyword record of `who` for a file named `name`, under the target of `word`
SignedMsg keywordRecord(const Identity &who, const QString &word, const QByteArray &root, const QString &name, qint64 expires,
                        int level = 0, quint64 size = 1000)
{
    RecordMsg r;
    r.expires = quint64(expires);
    r.file.emplace();
    r.file->root = root;
    r.file->size = size;
    r.file->name = name;
    r.file->sources = 1;
    SignedMsg s;
    s.body = r.encode();
    s.sigs = {{1, who.sign(signedInput(Kind::Keyword, keywordTarget(word, level), s.body))}};
    return s;
}

// one request, its answer
struct Asked {
    int type = 0;
    QByteArray body;
    bool done = false;
};
Asked ask(Node *from, QuicConn *to, Msg type, const QByteArray &body)
{
    Asked a;
    // the answer, however long a slow machine takes for it (a request no answer comes to ends after 30 s)
    from->request(to, type, body, 30000, [&a](int t, const QByteArray &b) { a.type = t; a.body = b; a.done = true; });
    (void)QTest::qWaitFor([&a] { return a.done; }, 31000);
    return a;
}

// a Store of `n` KEYWORD records of `who` under `word`, each for its own file
QByteArray keywordStore(const Identity &who, const QString &word, int n, qint64 expires)
{
    static int named = 0;
    KadRequestMsg kw;
    kw.kind = int(Kind::Keyword);
    kw.target = keywordTarget(word);
    kw.store.emplace();
    kw.store->signer = who.publicKey();
    for (int i = 0; i < n; ++i)
        kw.store->files << keywordRecord(who, word, randomBytes(32), QString("%1 %2.dat").arg(word).arg(++named), expires);
    return kw.encode();
}

// the results of a KadAnswer (field 10, read without its 4,096 bound); none for any other answer
QList<quint64> resultsOf(const Asked &a)
{
    QList<quint64> l;
    PbReader r(a.body);
    while (a.type == int(Msg::KadAnswer) && r.next())
        if (r.field() == 10 && !r.packedInto(&l, 1 << 20)) return QList<quint64>();
    return l;
}

// `n` requests, 50 on their way at a time (not one round trip each; a connection allows 100 streams at once):
// the answers by type
QMap<int, int> flood(Node *from, QuicConn *to, const QByteArray &body, int n, int round = 50)
{
    const auto types = std::make_shared<QMap<int, int>>();
    for (int sent = 0; sent < n;) {
        const int k = qMin(round, n - sent);
        const auto pending = std::make_shared<int>(k);
        for (int i = 0; i < k; ++i)
            from->request(to, Msg::KadRequest, body, 20000, [types, pending](int t, const QByteArray &) {
                ++(*types)[t];
                --*pending;
            });
        sent += k;
        if (!QTest::qWaitFor([pending] { return *pending == 0; }, 30000)) break;
    }
    return *types;
}

QPointer<QuicConn> connectTo(Node *from, const Contact &to)
{
    QPointer<QuicConn> c;
    from->reach(PeerAddr{to.id, to.ep, {}}, [&](QuicConn *x) { c = x; });
    for (int i = 0; i < 400 && !(c && from->session(c) && from->session(c)->helloDone); ++i) QTest::qWait(25);
    return c;
}

} // namespace

// 1 a reach test B accepted, 0 Error{BUSY}, -1 anything else
int probeAsk(Node *leaf, QuicConn *c, const QString &ep, int i)
{
    ReachTestMsg f;
    f.targetId = randomBytes(16);
    f.targetEp = Endpoint::parse(ep).wire();
    f.nonce = quint64(i + 1);
    const Asked a = ask(leaf, c, Msg::ReachTest, f.encode());
    ReachTestMsg got;
    if (a.type == int(Msg::ReachTest) && got.parse(a.body) && got.ok) return 1;
    return a.type == int(Msg::Error) ? 0 : -1;
}

// forwarders of several hosts and sites, 4 asks each
std::vector<std::unique_ptr<Node>> forwarders(const QStringList &at, QList<QPointer<QuicConn>> *conns, const Contact &to)
{
    std::vector<std::unique_ptr<Node>> l;
    for (const QString &a : at) {
        l.push_back(leafNode(false, QHostAddress(a)));
        if (!l.back()) return {};
        conns->append(connectTo(l.back().get(), to));
    }
    return l;
}

class TstEd3kRouter : public QObject {
    Q_OBJECT
private slots:
    void cleanup()                                      // a failed test leaves no scaled clock behind
    {
        Node::setSecondForTests(1000);
        Node::s_nowShift = 0;
    }
    // 2, 9.3, 9.4: a router reachable from outside says ROUTER and RELAY, relays for leaves behind a router and
    // probes for reach tests; no longer reachable, it drops all of it on new connections
    void routerRole()
    {
        Router r;
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        QCOMPARE(leaf->session(c)->hello.caps, quint64(CapRouter | CapRelay));
        QTRY_COMPARE_WITH_TIMEOUT(leaf->kad()->contacts(), 1, 5000);
        // as B of a reach test: one PROBE to the endpoint A names, 2 a minute per address
        ReachTestMsg f;
        f.targetId = leaf->id();
        f.targetEp = leaf->adopted().wire();
        f.nonce = 0x1234567890abcdefULL;
        QSignalSpy probes(leaf.get(), &Node::probeSeen);
        Asked a = ask(leaf.get(), c, Msg::ReachTest, f.encode());
        ReachTestMsg got;
        QCOMPARE(a.type, int(Msg::ReachTest));
        QVERIFY(got.parse(a.body) && got.ok);
        QTRY_COMPARE_WITH_TIMEOUT(probes.size(), 1, 5000);
        QCOMPARE(probes[0][0].toULongLong(), f.nonce);
        QCOMPARE(r.n->probesSent(), 1);
        a = ask(leaf.get(), c, Msg::ReachTest, f.encode());
        QVERIFY(got.parse(a.body) && got.ok);
        a = ask(leaf.get(), c, Msg::ReachTest, f.encode());
        QCOMPARE(a.type, int(Msg::Error));             // the third within a minute
        QCOMPARE(r.n->probesSent(), 2);
        // relays for a leaf behind a router, and the punch goes through it
        auto closed = leafNode(true), other = leafNode();
        closed->kad()->addSeed(r.contact, true);
        QTRY_COMPARE_WITH_TIMEOUT(closed->relays().size(), 1, 10000);
        QCOMPARE(r.n->relayedLeaves(), 1);
        PeerAddr p;
        p.id = closed->id();
        p.relays = closed->relays();
        QuicConn *punched = nullptr;
        bool called = false;
        other->reach(p, [&](QuicConn *x) { punched = x; called = true; });
        QTRY_VERIFY_WITH_TIMEOUT(called, 20000);
        QVERIFY(punched);
        QCOMPARE(punched->peerId(), closed->id());
        // reachability lost: a new connection sees no ROUTER and no RELAY; no records, no new relay, no PROBE
        r.n->setClosedForTests(true);
        QVERIFY(!r.n->actsAsRouter());
        auto late = leafNode();
        QPointer<QuicConn> lc = connectTo(late.get(), r.contact);
        QVERIFY(lc);
        QCOMPARE(late->session(lc)->hello.caps, quint64(0));
        KadRequestMsg store;
        store.kind = int(Kind::Source);
        store.target = randomBytes(16);
        store.store.emplace();
        store.store->source = PeerRec();
        a = ask(late.get(), lc, Msg::KadRequest, store.encode());
        KadAnswerMsg ka;
        QVERIFY(a.type == int(Msg::KadAnswer) && ka.parse(a.body));
        QVERIFY(!ka.responsible);
        RelayMsg reserve;
        reserve.reserve = true;
        a = ask(late.get(), lc, Msg::Relay, reserve.encode());
        ErrorMsg e;
        QVERIFY(a.type == int(Msg::Error) && e.parse(a.body));
        QCOMPARE(e.code, Err::Unsupported);
        f.targetId = late->id();
        f.targetEp = late->adopted().wire();
        a = ask(late.get(), lc, Msg::ReachTest, f.encode());
        ReachTestMsg declined;
        QCOMPARE(a.type, int(Msg::ReachTest));
        QVERIFY(declined.parse(a.body) && !declined.ok);
        QCOMPARE(r.n->relayedLeaves(), 1);             // the slot it held stays with its connection
        r.n->setClosedForTests(false);                 // reachable again: on the next connection
        auto back = leafNode();
        QPointer<QuicConn> bc = connectTo(back.get(), r.contact);
        QVERIFY(bc);
        QCOMPARE(back->session(bc)->hello.caps, quint64(CapRouter | CapRelay));
    }

    // 9.4: all relay slots taken: BUSY, and RELAY is cleared in Hello until one is free; behind a NAT, no ROUTER
    void relaySlotsAndClosedRouter()
    {
        Router r(1);
        auto l1 = leafNode(true), l2 = leafNode(true);
        l1->kad()->addSeed(r.contact, true);
        QTRY_COMPARE_WITH_TIMEOUT(l1->relays().size(), 1, 10000);
        QPointer<QuicConn> c = connectTo(l2.get(), r.contact);
        QVERIFY(c);
        QCOMPARE(l2->session(c)->hello.caps, quint64(CapRouter));
        RelayMsg reserve;
        reserve.reserve = true;
        const Asked a = ask(l2.get(), c, Msg::Relay, reserve.encode());
        ErrorMsg e;
        QVERIFY(a.type == int(Msg::Error) && e.parse(a.body));
        QCOMPARE(e.code, Err::Busy);
        // a router behind a NAT says nothing of it
        Router hidden(16, true);
        auto l3 = leafNode();
        QPointer<QuicConn> h = connectTo(l3.get(), hidden.contact);
        QVERIFY(h);
        QCOMPARE(l3->session(h)->hello.caps, quint64(0));
        QCOMPARE(l3->kad()->contacts(), 0);
        // and offers no relay: a Punch to it as relay is UNSUPPORTED, not NOT_FOUND (9.5; second audit, 10); an
        // open router without that leaf: NOT_FOUND
        PunchMsg punch;
        punch.peerId = randomBytes(16);
        punch.nonce = 7;
        const auto punchError = [&](Node *from, QuicConn *to) {
            const Asked p = ask(from, to, Msg::Punch, punch.encode());
            ErrorMsg pe;
            return p.type == int(Msg::Error) && pe.parse(p.body) ? int(pe.code) : -1;
        };
        QCOMPARE(punchError(l3.get(), h), int(Err::Unsupported));
        QCOMPARE(punchError(l2.get(), c), int(Err::NotFound));
    }

    // spec 334c62b, 9.4: a leaf's Reserve on a second connection takes no second slot, but that connection's
    // address is checked against the other leaves (it was let through); at most 6 leaves of one block, or half the
    // slots when that is more (16 slots here: 8)
    void relayLimitsOnEveryConnection()
    {
        Router r(16, false, {}, false);                // loopback addresses counted as public ones
        RelayMsg reserve;
        reserve.reserve = true;
        const auto reserveFrom = [&](Node *n) {
            QPointer<QuicConn> c = connectTo(n, r.contact);
            if (!c) return -1;
            const Asked a = ask(n, c, Msg::Relay, reserve.encode());
            ErrorMsg e;
            return a.type == int(Msg::Relay) ? 0 : a.type == int(Msg::Error) && e.parse(a.body) ? int(e.code) : -1;
        };
        auto b1 = leafNode(false, QHostAddress("127.0.0.2")), b2 = leafNode(false, QHostAddress("127.0.0.2"));
        const auto id = Identity::generate();
        auto a1 = leafNode(false, QHostAddress("127.0.0.3"), id), a2 = leafNode(false, QHostAddress("127.0.0.2"), id);
        if (!b1 || !b2 || !a1 || !a2) QSKIP("needs the loopback addresses 127.0.0.2 and 127.0.0.3");
        QCOMPARE(reserveFrom(b1.get()), 0);
        QCOMPARE(reserveFrom(b2.get()), 0);
        QCOMPARE(reserveFrom(a1.get()), 0);
        QCOMPARE(reserveFrom(a2.get()), int(Err::Busy));   // the same leaf, from a host holding 2 already
        QCOMPARE(r.n->relayedLeaves(), 3);
        std::vector<std::unique_ptr<Node>> l;
        int ok = 0, busy = 0;
        for (int i = 0; i < 10; ++i) {
            l.push_back(leafNode(false, QHostAddress(QString("127.0.%1.1").arg(10 + i))));
            if (!l.back()) QSKIP("needs the loopback addresses 127.0.10.1 to 127.0.19.1");
            const int got = reserveFrom(l.back().get());
            ok += got == 0;
            busy += got == int(Err::Busy);
        }
        QCOMPARE(ok, 8 - 3);                           // the block 127.0/16 holds 3 already
        QCOMPARE(busy, 5);
    }

    // 10.3: responsible while fewer than K known contacts are closer to the target than its own routing ID
    void responsibility()
    {
        Router r;
        Kad *k = r.n->kad();
        const QByteArray own = k->ownRoutingForTests();
        QByteArray opposite = own;
        for (char &ch : opposite) ch = char(~ch);           // as far from the own routing ID as can be
        QVERIFY(k->responsibleFor(opposite));
        for (int i = 0; i < 10; ++i) k->insertForTests({randomBytes(16), Endpoint::parse(QString("127.0.0.%1:%2").arg(2 + i).arg(5000 + i))});
        QCOMPARE(k->contacts(), 10);
        QVERIFY(!k->responsibleFor(opposite));              // ten closer to it
        QVERIFY(k->responsibleFor(own));
        auto leaf = leafNode();
        QVERIFY(!leaf->kad()->responsibleFor(own));        // a leaf never is
    }

    // a leaf publishes to a router, another finds the file and its source there, with no index node
    void publishAndSearchAtARouter()
    {
        Router r;
        User a, b;
        const QByteArray content = randomBytes(300000);
        a.p->setSharedFiles({a.lib.add("Big.Buck.Bunny.router.mkv", content)});
        a.p->start();
        b.p->start();
        a.p->addServer(nodeLink(r.contact), {});
        b.p->addServer(nodeLink(r.contact), {});
        QVERIFY(r.n->kad()->records());               // a router keeps records
        QTRY_COMPARE_WITH_TIMEOUT(r.n->kad()->records()->sources(), 1, 30000);
        const auto under = [&](const char *word) {     // keywords go out one by one
            KadAnswerMsg x;
            r.n->kad()->records()->findFiles(keywordTarget(word), {}, &x, QDateTime::currentSecsSinceEpoch());
            return int(x.files.size());
        };
        QTRY_COMPARE_WITH_TIMEOUT(under("router"), 1, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(b.p->node()->kad()->contacts() == 1, 10000);
        QSignalSpy hits(b.p.get(), &NetworkPlugin::searchHits), done(b.p.get(), &NetworkPlugin::searchDone);
        SearchQuery q;
        q.id = 3;
        q.text = "bunny router";
        b.p->search(q);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 20000);
        QCOMPARE(hits.size(), 1);
        QSignalSpy found(b.p.get(), &NetworkPlugin::sourcesFound);
        FileHashes h;
        h.blake3 = mx::hash::Blake3::hash(content);
        b.p->findSources("d", h, content.size(), {});
        QTRY_COMPARE_WITH_TIMEOUT(found.size(), 1, 20000);
    }

    // second audit, answer 3 (10.4 "Deadline", 10.8 "Publisher", decided 2026-12-07): a store no node took but
    // 4 distinct nodes declined is settled until the next refresh; fewer declining: again after 10 min. Fix round:
    // for a KEYWORD, REJECTED (a per-address or per-publisher limit) counts as declining, not as settled
    // (keyword-load.md 3); the routers then hold a record of another publisher under each word and take no
    // further file of a key
    void declinedStores()
    {
        const QSet<int> both{int(Kind::Source), int(Kind::Keyword)}, sources{int(Kind::Source)};
        const auto other = Identity::generate();
        const QString name = "Declined.sample.mkv";
        const QStringList words = nameWords(name).words;
        for (const bool rejecting : {false, true})
        for (const int routers : {5, 2}) {
            std::vector<std::unique_ptr<Router>> rs;
            for (int i = 0; i < routers; ++i) {
                rs.push_back(std::make_unique<Router>(16, false, rejecting ? sources : both));
                if (!rejecting) continue;
                RecordStore *m = rs.back()->n->kad()->records();
                m->filesPerKey = 0;
                const qint64 t = QDateTime::currentSecsSinceEpoch();
                for (const QString &w : words)
                    QCOMPARE(m->putKeyword(keywordTarget(w), 0, keywordRecord(*other, w, randomBytes(32), w + " other.dat", t + 3600),
                                           other->publicKey(), site(1), t),
                             Stored);
            }
            User a;
            const QByteArray content = randomBytes(300000), root = mx::hash::Blake3::hash(content);
            a.p->setSharedFiles({a.lib.add(name, content)});
            a.p->start();
            QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + root.toHex())), 10000);
            for (const auto &r : rs) a.p->addServer(nodeLink(r->contact), {});
            QTRY_COMPARE_WITH_TIMEOUT(a.p->node()->kad()->contacts(), routers, 20000);
            const qint64 minute = 60000, settled = 3 * 3600000;
            if (routers >= 4) {
                QTRY_VERIFY_WITH_TIMEOUT(a.p->publisher()->sourceDueIn(root) > settled, 30000);      // 4 h less 10 min
                QTRY_VERIFY_WITH_TIMEOUT(a.p->publisher()->keywordDueIn("declined") > settled, 30000);
            } else {
                QTRY_VERIFY_WITH_TIMEOUT(a.p->publisher()->sourceDueIn(root) > 5 * minute, 30000);
                QVERIFY(a.p->publisher()->sourceDueIn(root) <= 10 * minute);
                QTRY_VERIFY_WITH_TIMEOUT(a.p->publisher()->keywordDueIn("declined") > 5 * minute, 30000);
                QVERIFY(a.p->publisher()->keywordDueIn("declined") <= 10 * minute);
            }
            for (const auto &r : rs) QCOMPARE(r->n->kad()->records()->records(), rejecting ? int(words.size()) : 0);
        }
    }

    // second audit, head drift: KEYWORD records up to 7 days are stored now (10.3 "7-day switch"); `spill` lasts the
    // kind's record lifetime after a FULL; the publisher signs 24 h until 2026-12-20, 7 days from then, and stores
    // again 2 h before the end
    void sevenDayRecords()
    {
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const qint64 day = 24 * 3600;
        const auto id = Identity::generate(), other = Identity::generate();
        const QByteArray target = keywordTarget("weekword");
        RecordStore m(false);
        QCOMPARE(m.putKeyword(target, 0, keywordRecord(*id, "weekword", randomBytes(32), "weekword a.dat", t + 7 * day),
                              id->publicKey(), site(1), t),
                 Stored);
        QCOMPARE(m.putKeyword(target, 0, keywordRecord(*id, "weekword", randomBytes(32), "weekword b.dat", t + 7 * day + 2 * 3600),
                              id->publicKey(), site(2), t),
                 Rejected);                            // more than 7 days (and an hour for clocks)
        m.levelSize = 1;
        QCOMPARE(m.putKeyword(target, 0, keywordRecord(*other, "weekword", randomBytes(32), "weekword c.dat", t + 7 * day),
                              other->publicKey(), site(3), t),
                 Full);
        QVERIFY(m.spill(target, int(Kind::Keyword), t + 3 * day));   // not 24 h: the kind's lifetime, 7 days
        // third audit: FileInfo.size is any uint64 (10.7 bounds no size): a record of 2^63 + 5 bytes is stored
        m.levelSize = 100000;
        QCOMPARE(m.putKeyword(target, 0, keywordRecord(*id, "weekword", randomBytes(32), "weekword d.dat", t + 3600, 0, (quint64(1) << 63) + 5),
                              id->publicKey(), site(4), t),
                 Stored);
        QVERIFY(!m.spill(target, int(Kind::Keyword), t + 7 * day + 1));
        // the publisher
        QCOMPARE(signedLifeAt(kSevenDaySwitch - 1), day);
        QCOMPARE(signedLifeAt(kSevenDaySwitch), 7 * day);
        Router r;
        User a;
        const QByteArray content = randomBytes(300000), root = mx::hash::Blake3::hash(content);
        a.p->setSharedFiles({a.lib.add("Weekword.sample.mkv", content)});
        a.p->start();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + root.toHex())), 10000);
        const auto signedFor = [&](qint64 at) {
            Publisher::s_clockShift = at - QDateTime::currentSecsSinceEpoch();
            RecordMsg rec;
            const bool ok = rec.parse(a.p->publisher()->recordForTests(root, keywordTarget("weekword")).body);
            const qint64 life = qint64(rec.expires) - at;
            Publisher::s_clockShift = 0;
            return ok ? life : -1;
        };
        QVERIFY(qAbs(signedFor(kSevenDaySwitch - 3600) - day) <= 5);
        QVERIFY(qAbs(signedFor(kSevenDaySwitch + 60) - 7 * day) <= 5);
        // stored at a router: again 2 h before the records end
        a.p->addServer(nodeLink(r.contact), {});
        const auto under = [&] {
            KadAnswerMsg x;
            r.n->kad()->records()->findFiles(keywordTarget("weekword"), {}, &x, QDateTime::currentSecsSinceEpoch());
            return int(x.files.size());
        };
        QTRY_COMPARE_WITH_TIMEOUT(under(), 1, 30000);
        const qint64 due = (signedLifeAt(QDateTime::currentSecsSinceEpoch()) - kRestoreBeforeEnd) * 1000;
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(a.p->publisher()->keywordDueIn("weekword") - due) < 60000, 5000);
    }

    // [small-611] 10.7 (spec 4e0a596): a publisher that replaces its own record signs a later `expires` than before.
    // Two signings in one second and a clock set back by up to an hour sign the last one + 1 s, and a storing node
    // takes the second as newer; a clock set back further, or a switch back from 7 days to 24 h, signs as now (more
    // would be past a storing node's bound); later signings follow the clock again
    void replacedRecordSignsLater()
    {
        const qint64 day = 24 * 3600;
        User a;
        const QByteArray content = randomBytes(300000), root = mx::hash::Blake3::hash(content);
        a.p->setSharedFiles({a.lib.add("Zorblat Sample Notes.mkv", content)});
        a.p->start();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + root.toHex())), 10000);
        const QByteArray target = keywordTarget("zorblat");
        const auto sign = [&](qint64 at, RecordMsg *rec) {
            Publisher::s_clockShift = at - QDateTime::currentSecsSinceEpoch();
            const SignedMsg m = a.p->publisher()->recordForTests(root, target);
            Publisher::s_clockShift = 0;
            if (rec) rec->parse(m.body);
            return m;
        };
        const qint64 t0 = QDateTime::currentSecsSinceEpoch();
        const qint64 base = t0 < kSevenDaySwitch ? t0 : t0 + 30 * day;   // a day of one lifetime: 7 days from the switch on
        const qint64 life = signedLifeAt(base);
        RecordMsg r1, r2, r3, r4, r5, r6;
        const SignedMsg m1 = sign(base, &r1), m2 = sign(base, &r2);
        QVERIFY(qAbs(qint64(r1.expires) - (base + life)) <= 2);
        QCOMPARE(qint64(r2.expires), qint64(r1.expires) + 1);   // the same second: + 1 s
        sign(base - 600, &r3);                                   // the clock 10 min back
        QCOMPARE(qint64(r3.expires), qint64(r2.expires) + 1);
        sign(base - 3 * 3600, &r4);                              // 3 h back: as now, the bound is an hour
        QCOMPARE(qint64(r4.expires), base - 3 * 3600 + life);
        sign(base + 60, &r5);                                    // the clock goes on: as now again
        QCOMPARE(qint64(r5.expires), base + 60 + life);
        sign(kSevenDaySwitch + 60, nullptr);                     // 7 days, then back before the switch: 24 h
        sign(kSevenDaySwitch - 600, &r6);
        QCOMPARE(qint64(r6.expires), kSevenDaySwitch - 600 + day);
        // a storing node takes the record signed in the same second as newer (not OLDER)
        RecordStore m(false);
        const QByteArray key = a.p->node()->quic()->identity().publicKey();
        const qint64 t = base;
        QCOMPARE(m.putKeyword(target, 0, m1, key, site(1), t), Stored);
        QCOMPARE(m.putKeyword(target, 0, m2, key, site(1), t), Stored);
    }

    // 10.3 order of checks at a router: level only for KEYWORD searches; load in every KEYWORD answer; other
    // kinds of version 1 declined record by record; over the rate per kind BUSY per record, Error for a search;
    // over what the node answers in a minute, Error{BUSY}
    void answersOfARouter()
    {
        Router r;
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        const auto answer = [&](const QByteArray &req, KadAnswerMsg *out) {
            const Asked a = ask(leaf.get(), c, Msg::KadRequest, req);
            if (out) *out = KadAnswerMsg();
            return a.type == int(Msg::KadAnswer) && (!out || out->parse(a.body)) ? 0 : a.type;
        };
        KadRequestMsg src;
        src.kind = int(Kind::Source);
        src.target = randomBytes(16);
        src.level = 16;                                // ignored for SOURCE
        src.store.emplace();
        src.store->source = PeerRec();
        KadAnswerMsg a;
        QCOMPARE(answer(src.encode(), &a), 0);
        QVERIFY(a.responsible);
        QCOMPARE(a.results.value(0, 0), quint64(Stored));
        QCOMPARE(r.n->kad()->records()->sources(), 1);
        // a source record of a wrong byte length: that record REJECTED, not the request MALFORMED (spec 334c62b)
        KadRequestMsg odd = src;
        odd.target = randomBytes(16);
        odd.store->source->relays4 = QByteArray(21, 'r');
        QCOMPARE(answer(odd.encode(), &a), 0);
        QCOMPARE(a.results, QList<quint64>({quint64(Rejected)}));
        QCOMPARE(r.n->kad()->records()->sources(), 1);
        // an unknown StoreResult reads as REJECTED (10.3, spec 334c62b)
        {
            PbWriter w;
            w.packed(10, {quint64(Stored), 99});
            KadAnswerMsg u;
            QVERIFY(u.parse(w.out));
            QCOMPARE(u.results, QList<quint64>({quint64(Stored), quint64(Rejected)}));
        }
        KadRequestMsg kw;
        kw.kind = int(Kind::Keyword);
        kw.target = keywordTarget("commonword");
        QCOMPARE(answer(kw.encode(), &a), 0);           // contacts only: responsible, with load
        QVERIFY(a.responsible);
        QCOMPARE(a.load, 0u);
        kw.search.emplace();
        kw.level = 16;
        QCOMPARE(answer(kw.encode(), &a), 0);
        QVERIFY(!a.responsible);                       // a KEYWORD search above level 15
        kw.level = 0;
        const auto id = Identity::generate();
        kw.search.reset();
        kw.store.emplace();
        kw.store->signer = id->publicKey();
        kw.store->files = {keywordRecord(*id, "commonword", randomBytes(32), "commonword one.dat", QDateTime::currentSecsSinceEpoch() + 3600)};
        r.n->kad()->records()->levelSize = 4;
        QCOMPARE(answer(kw.encode(), &a), 0);
        QCOMPARE(a.results.value(0, 9), quint64(Stored));
        QCOMPARE(a.load, 25u);                         // one file of four
        KadRequestMsg only;
        only.kind = int(Kind::Keyword);
        only.target = keywordTarget("commonword");
        QCOMPARE(answer(only.encode(), &a), 0);         // contacts only: load and spill all the same (10.8)
        QVERIFY(a.responsible);
        QCOMPARE(a.load, 25u);
        kw.level = 16;
        kw.target = keywordTarget("commonword", 16);
        QCOMPARE(answer(kw.encode(), &a), 0);
        QCOMPARE(a.results.value(0, 9), quint64(Rejected));
        // a kind of an extension (ALIAS, 13), stored by every ROUTER (10.3): two records whose bodies are no
        // records, both REJECTED; none: MALFORMED
        SignedMsg junk;
        junk.body = "one";
        PbWriter store;
        store.bytes(11, junk.encode());
        junk.body = "two";
        store.bytes(11, junk.encode());
        PbWriter req;
        req.bytes(1, randomBytes(16));
        req.num(3, 13);
        req.alwaysBytes(5, store.out);
        QCOMPARE(answer(req.out, &a), 0);
        QVERIFY(a.responsible);
        QCOMPARE(a.results, QList<quint64>({quint64(Rejected), quint64(Rejected)}));
        PbWriter empty;
        empty.bytes(1, randomBytes(16));
        empty.num(3, 13);
        empty.alwaysBytes(5, QByteArray());
        QCOMPARE(answer(empty.out, nullptr), int(Msg::Error));
        // over the rate of one kind: a store BUSY for every record, a search Error{BUSY}
        r.n->kad()->maxPerKind = 0;
        src.target = randomBytes(16);
        src.level = 0;
        QCOMPARE(answer(src.encode(), &a), 0);
        QCOMPARE(a.results.value(0, 9), quint64(BusyResult));
        KadRequestMsg find;
        find.kind = int(Kind::Source);
        find.target = src.target;
        find.search.emplace();
        QCOMPARE(answer(find.encode(), nullptr), int(Msg::Error));
        // what the router answers in a minute: records no more, contacts still (routing never starves)
        r.n->kad()->maxPerKind = 1000;
        r.n->kad()->maxAnswers = 0;
        QCOMPARE(answer(find.encode(), nullptr), int(Msg::Error));
        find.search.reset();
        QCOMPARE(answer(find.encode(), &a), 0);
        // an index node without ROUTER answers kinds it does not keep as a non-responsible node (11)
        IndexNode index;
        QPointer<QuicConn> ic = connectTo(leaf.get(), index.contact);
        QVERIFY(ic);
        c = ic;
        QCOMPARE(answer(req.out, &a), 0);
        QVERIFY(!a.responsible);
    }

    // 10.3 "Paging": by H("ed3k v1 page", salt || ...) with the node's own random salt, not by root or node ID
    void pagingBySalt()
    {
        RecordStore s(false);
        const QByteArray salt = randomBytes(32);
        s.setPageSaltForTests(salt);
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const QByteArray target = keywordTarget("commonword");
        QList<QPair<QByteArray, QByteArray>> want;     // page key, root
        for (int i = 0; i < 150; ++i) {
            const auto id = Identity::generate();
            const QByteArray root = randomBytes(32);
            QCOMPARE(s.putKeyword(target, 0, keywordRecord(*id, "commonword", root, QString("commonword %1.dat").arg(i), t + 3600),
                                  id->publicKey(), site(i % 200, 1 + i / 200), t),
                     Stored);
            want << qMakePair(H("ed3k v1 page", salt + root + id->publicKey(), 16), root);
        }
        std::sort(want.begin(), want.end());
        KadAnswerMsg a;
        s.findFiles(target, {}, &a, t);
        QCOMPARE(a.files.size(), 100);
        QVERIFY(a.more);
        RecordMsg rec;
        for (int i = 0; i < 100; ++i) {
            QVERIFY(rec.parse(a.files[i].body));
            QCOMPARE(rec.file->root, want[i].second);
        }
        QueryMsg q;
        q.offset = 100;
        KadAnswerMsg b;
        s.findFiles(target, q, &b, t);
        QCOMPARE(b.files.size(), 50);
        QVERIFY(!b.more);
        QVERIFY(rec.parse(b.files[0].body));
        QCOMPARE(rec.file->root, want[100].second);
        // sources by node ID
        const QByteArray file = randomBytes(16);
        QList<QPair<QByteArray, QByteArray>> nodes;
        for (int i = 0; i < 30; ++i) {
            const QByteArray id = randomBytes(16);
            PeerRec p;
            p.ep4 = site(i).wire();
            QCOMPARE(s.putSource(file, id, p, {}, site(i), t), Stored);
            nodes << qMakePair(H("ed3k v1 page", salt + id, 16), id);
        }
        std::sort(nodes.begin(), nodes.end());
        KadAnswerMsg c;
        s.findSources(file, 0, &c, t);
        QCOMPARE(c.sources.size(), 30);
        for (int i = 0; i < 30; ++i) QCOMPARE(c.sources[i].id, nodes[i].second);
    }

    // 10.8 store rules (review bug 10, spec 334c62b): the 3 kept by site rank, the short-expires rule, a Store with
    // signer never takes another publisher's place of another site, a direct Store credits one made with signer; a
    // renewal from a new site counts at that site; the quota held half the lifetime; a source renewal from a new
    // host at its limit is REJECTED and the held record stays
    void storeRules()
    {
        RecordStore s(false);
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const QByteArray target = keywordTarget("commonword"), root = randomBytes(32);
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 5; ++i) ids << Identity::generate();
        const auto put = [&](int who, const Endpoint &from, bool signer = false, qint64 expires = 3600) {
            return s.putKeyword(target, 0, keywordRecord(*ids[who], "commonword", root, "commonword x.dat", t + expires),
                                ids[who]->publicKey(), from, t, signer);
        };
        // spec 334c62b: the 3 kept by H("ed3k v1 keep", salt || target || root || site), lowest kept; S by that rank
        const QByteArray salt = randomBytes(32);
        s.setPageSaltForTests(salt);
        QList<Endpoint> S;
        for (int i = 0; i < 30; ++i) S << site(30 + i);
        const auto rank = [&](const Endpoint &e) { return H("ed3k v1 keep", salt + target + root + groupKey(e, Group::Site), 32); };
        std::sort(S.begin(), S.end(), [&](const Endpoint &x, const Endpoint &y) { return rank(x) < rank(y); });
        const auto kept = [&](std::initializer_list<int> who) {
            QSet<QByteArray> want;
            for (int w : who) want.insert(ids[w]->publicKey());
            return s.keptKeysForTests(target, root) == want;
        };
        QCOMPARE(put(0, S[1]), Stored);
        QCOMPARE(put(1, S[3]), Stored);
        QCOMPARE(put(2, S[5]), Stored);
        QCOMPARE(put(3, S[0], true), Rejected);         // with signer: no place of another publisher of another site
        QCOMPARE(put(3, S[7], true), Stored);           // ranked above all kept: no place to take, STORED
        QVERIFY(kept({0, 1, 2}));
        const qint64 half = kKeywordMaxLife / 2;        // the kind's lifetime, 7 days (fourth fix round, 4)
        QCOMPARE(put(3, S[0], false, 1800), Stored);    // less time left than the victim's: not kept
        QVERIFY(kept({0, 1, 2}));
        QCOMPARE(put(3, S[0]), Stored);                 // ranked below the worst kept (S[5]): takes 2's place
        QVERIFY(kept({0, 1, 3}));
        QCOMPARE(put(4, S[0], true), Stored);           // its own site's place (rule 2)
        QVERIFY(kept({0, 1, 4}));
        // 10.7: the record held from a Store with signer, now in a direct Store: STORED (the site is credited), once
        QCOMPARE(put(4, S[0]), Stored);
        QCOMPARE(put(4, S[0]), Older);
        // fourth fix round, 3: matching is an equal `expires` or equal bytes, here another name of an equal `expires`
        const auto named = [&](const QString &name, const Endpoint &from, bool signer) {
            return s.putKeyword(target, 0, keywordRecord(*ids[4], "commonword", root, name, t + 5000), ids[4]->publicKey(), from, t, signer);
        };
        QCOMPARE(named("commonword x.dat", S[0], true), Stored);
        QCOMPARE(named("commonword z.dat", S[0], false), Stored);
        QCOMPARE(named("commonword z.dat", S[0], false), Older);
        // a file counts for a site while a kept record of it has that site: rule 1 from a new site at its limit
        s.filesPerSite = 1;
        const QByteArray other = randomBytes(32);
        QCOMPARE(s.putKeyword(target, 0, keywordRecord(*ids[0], "commonword", other, "commonword y.dat", t + 3600),
                              ids[0]->publicKey(), site(9), t),
                 Stored);
        QCOMPARE(put(1, site(9), false, 7200), Rejected);   // renewal of publisher 1 from site 9, which is full
        QCOMPARE(put(1, S[3], false, 7200), Stored);        // from its own site it renews
        // the quota: a file counts for its key at least half the lifetime from its store, also expired (10.8)
        RecordStore q(false);
        q.filesPerKey = 1;
        const auto quota = [&](const QByteArray &r, qint64 now, qint64 expires) {
            return q.putKeyword(target, 0, keywordRecord(*ids[0], "commonword", r, "commonword q.dat", now + expires), ids[0]->publicKey(),
                                site(1), now);
        };
        const QByteArray r1 = randomBytes(32), r2 = randomBytes(32);
        QCOMPARE(quota(r1, t, 600), Stored);
        q.expire(t + 601);
        QCOMPARE(quota(r2, t + 601, 3600), Rejected);
        q.expire(t + half - 1);
        QCOMPARE(quota(r2, t + half - 1, 3600), Rejected);
        q.expire(t + half);
        QCOMPARE(quota(r2, t + half, 3600), Stored);
        // the guard against short expires uses half the kind's lifetime too (fourth fix round, 4): against kept records
        // of 2 days left, one of 1 day is not kept (half of 24 h, 12 h, would have let it in)
        RecordStore g(false);
        g.setPageSaltForTests(salt);
        const auto guard = [&](int who, const Endpoint &from, qint64 expires) {
            return g.putKeyword(target, 0, keywordRecord(*ids[who], "commonword", root, "commonword x.dat", t + expires),
                                ids[who]->publicKey(), from, t);
        };
        QCOMPARE(guard(0, S[1], 2 * 86400), Stored);
        QCOMPARE(guard(1, S[3], 2 * 86400), Stored);
        QCOMPARE(guard(2, S[5], 2 * 86400), Stored);
        QCOMPARE(guard(3, S[0], 86400), Stored);
        QCOMPARE(g.keptKeysForTests(target, root), QSet<QByteArray>({ids[0]->publicKey(), ids[1]->publicKey(), ids[2]->publicKey()}));
        // 7.1 (spec 334c62b): a file of size 0 only with the root of no bytes
        const QByteArray none = QByteArray::fromHex("af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");
        QCOMPARE(q.putKeyword(target, 0, keywordRecord(*ids[1], "commonword", randomBytes(32), "commonword e.dat", t + 3600, 0, 0),
                              ids[1]->publicKey(), site(2), t),
                 Rejected);
        QCOMPARE(q.putKeyword(target, 0, keywordRecord(*ids[1], "commonword", none, "commonword e.dat", t + 3600, 0, 0),
                              ids[1]->publicKey(), site(2), t),
                 Stored);
        // sources: 8 a host per file; a renewal from a new host counts there
        const QByteArray file = randomBytes(16);
        PeerRec p;
        for (int i = 0; i < 8; ++i) QCOMPARE(s.putSource(file, randomBytes(16), p, {}, site(20, 1), t), Stored);
        const QByteArray mover = randomBytes(16);
        QCOMPARE(s.putSource(file, mover, p, "name", site(21, 1), t), Stored);
        QCOMPARE(s.putSource(file, mover, p, "moved", site(20, 1), t), Rejected);
        KadAnswerMsg a;
        s.findSources(file, 0, &a, t);
        QVERIFY(a.fileNames.contains("name"));
        QCOMPARE(s.putSource(file, mover, p, "again", site(21, 1), t), Stored);
        // a renewal without a name keeps the one held (10.3, spec 334c62b)
        QCOMPARE(s.putSource(file, mover, p, {}, site(21, 1), t + 1), Stored);
        KadAnswerMsg b;
        s.findSources(file, 0, &b, t + 1);
        QVERIFY(b.fileNames.contains("again"));
    }

    // fourth fix round, 5 (10.8): a file whose records expired, kept for the quota, counts for its key and site only:
    // not toward the level's files (FULL) nor toward `load`
    void heldForQuotaOnly()
    {
        RecordStore s(false);
        s.levelSize = 1;
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const QByteArray target = keywordTarget("commonword");
        const auto a = Identity::generate(), b = Identity::generate();
        QCOMPARE(s.putKeyword(target, 0, keywordRecord(*a, "commonword", randomBytes(32), "commonword a.dat", t + 600),
                              a->publicKey(), site(1), t),
                 Stored);
        QCOMPARE(s.load(target), 100u);
        s.expire(t + 601);
        QCOMPARE(s.files(), 1);                         // still held, for the quota
        QCOMPARE(s.load(target), 0u);
        QCOMPARE(s.putKeyword(target, 0, keywordRecord(*b, "commonword", randomBytes(32), "commonword b.dat", t + 3600),
                              b->publicKey(), site(2), t + 601),
                 Stored);                               // not FULL
        QCOMPARE(s.load(target), 100u);
    }

    // third audit, N2: a record kept only for the quota keeps no body; review of 0862668, H-1: it still counts as a
    // record (of the node, its host and site) at its reduced size, while its file counts for its key (10.8)
    void quotaHoldsNoBody()
    {
        RecordStore s(false);
        s.filesPerKey = 1;
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const QByteArray target = keywordTarget("commonword");
        const auto a = Identity::generate();
        QCOMPARE(s.putKeyword(target, 0, keywordRecord(*a, "commonword", randomBytes(32), "commonword a.dat", t + 600),
                              a->publicKey(), site(1), t),
                 Stored);
        QCOMPARE(s.records(), 1);
        const qint64 before = s.bytes();
        s.expire(t + 601);
        QCOMPARE(s.records(), 1);
        QCOMPARE(s.quotaHeld(), 1);
        QVERIFY2(s.bytes() < before - 300 && s.bytes() > 0, qPrintable(QString("%1 %2").arg(s.bytes()).arg(before)));
        QCOMPARE(s.putKeyword(target, 0, keywordRecord(*a, "commonword", randomBytes(32), "commonword c.dat", t + 3600),
                              a->publicKey(), site(1), t + 601),
                 Rejected);                             // the quota: its key holds a file
    }

    // review of 0862668, H-1 (the reviewer's experiment C): a publisher cycling records with `expires` a minute ahead
    // under new keys and sites; each minute's expire() keeps them for the quota (3.5 days). They count, so the store
    // never holds more than maxRecords entries, nor a host more than maxPerHost, and its bytes stay counted
    void quotaOnlyRecordsAreBounded()
    {
        RecordStore s(false);
        s.maxRecords = 500;
        s.maxPerHost = 500;
        s.maxPerSite = 500;
        s.maxBytes = 1 << 20;
        const QByteArray target = keywordTarget("cycleword");
        const qint64 t0 = QDateTime::currentSecsSinceEpoch();
        std::vector<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 50; ++i) ids.push_back(Identity::generate());
        int stored = 0;
        for (int c = 0; c < 100; ++c) {
            const qint64 t = t0 + c * 120;
            const Identity &who = *ids[size_t(c / 2)];
            for (int i = 0; i < 500; ++i)
                stored += s.putKeyword(target, 0, keywordRecord(who, "cycleword", randomBytes(32), QString("cycleword c%1 f%2.dat").arg(c).arg(i), t + 60),
                                       who.publicKey(), site(c / 4 + 1), t) == Stored;
            s.expire(t + 61);
        }
        QVERIFY2(s.files() <= s.maxRecords, qPrintable(QString("%1 held, %2 counted").arg(s.files()).arg(s.records())));
        QCOMPARE(s.records(), s.files());               // every entry held counts
        QCOMPARE(s.quotaHeld(), s.files());
        QVERIFY2(stored > 0 && stored <= 500, qPrintable(QString::number(stored)));   // 2,900 before the fix
        QVERIFY(s.bytes() > 500 * 200 && s.bytes() <= s.maxBytes);
    }

    // review of 0862668, H-1 (the reviewer's experiment D): a host at maxPerHost whose records expired holds them for
    // the quota; they still count, so it stores no further file, and its renewals of them replace records that
    // counted: never more than maxPerHost
    void quotaRenewalWithinTheHostLimit()
    {
        RecordStore s(false);
        s.maxPerHost = 10;
        const QByteArray target = keywordTarget("renewword");
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        QList<QByteArray> roots;
        for (int i = 0; i < 10; ++i) {
            roots << randomBytes(32);
            QCOMPARE(s.putKeyword(target, 0, keywordRecord(*id, "renewword", roots.last(), QString("renewword r%1.dat").arg(i), t + 60), id->publicKey(), site(1), t), Stored);
        }
        s.expire(t + 61);
        int fresh = 0;
        for (int i = 0; i < 10; ++i)
            fresh += s.putKeyword(target, 0, keywordRecord(*id, "renewword", randomBytes(32), QString("renewword s%1.dat").arg(i), t + 3600), id->publicKey(), site(1), t + 62) == Stored;
        QCOMPARE(fresh, 0);                             // its quota-only records count for the host
        int renewed = 0;
        for (int i = 0; i < 10; ++i)
            renewed += s.putKeyword(target, 0, keywordRecord(*id, "renewword", roots[i], QString("renewword r%1.dat").arg(i), t + 3600), id->publicKey(), site(1), t + 63) == Stored;
        QCOMPARE(renewed, 10);
        QCOMPARE(s.records(), 10);
        QCOMPARE(s.quotaHeld(), 0);
    }

    // 10.8: the level size: FULL for a new file, a held one renewed; spill set for the record lifetime; load;
    // review item "ext empty, exts set": a name without extension does not match; a whole store out of bytes: BUSY
    void loadSpillAndBounds()
    {
        RecordStore s(false);
        s.levelSize = 2;
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const QByteArray target = keywordTarget("commonword");
        const auto id = Identity::generate();
        const QByteArray r1 = randomBytes(32), r2 = randomBytes(32), r3 = randomBytes(32);
        const auto put = [&](const QByteArray &root, const QString &name, qint64 expires = 3600) {
            return s.putKeyword(target, 0, keywordRecord(*id, "commonword", root, name, t + expires), id->publicKey(), site(1), t);
        };
        QCOMPARE(put(r1, "commonword one.mkv"), Stored);
        QCOMPARE(s.load(target), 50u);
        QVERIFY(!s.spill(target, int(Kind::Keyword), t));
        QCOMPARE(put(r2, "commonword two"), Stored);
        QCOMPARE(put(r3, "commonword three.mkv"), Full);
        QCOMPARE(put(r1, "commonword one.mkv", 7200), Stored);   // a held file is renewed while full
        QCOMPARE(s.load(target), 100u);
        QVERIFY(s.spill(target, int(Kind::Keyword), t));
        QVERIFY(s.spill(target, int(Kind::Keyword), t + 23 * 3600));    // the record answered FULL lived 1 h:
        QVERIFY(s.spill(target, int(Kind::Keyword), t + 6 * 24 * 3600)); // spill lasts the kind's lifetime, 7 days
        QVERIFY(!s.spill(target, int(Kind::Keyword), t + 7 * 24 * 3600 + 1));
        QueryMsg q;
        q.exts = {"mkv", "avi"};
        KadAnswerMsg a;
        s.findFiles(target, q, &a, t);
        QCOMPARE(a.files.size(), 1);                   // not the one without an extension
        // bytes: the store as a whole is out of room
        RecordStore small(false);
        small.maxBytes = 2000;
        int stored = 0;
        StoreResult last = Stored;
        for (int i = 0; i < 20 && last == Stored; ++i) {
            last = small.putSource(randomBytes(16), randomBytes(16), PeerRec(), QString(200, 'n'), site(i), t);
            stored += last == Stored;
        }
        QCOMPARE(last, BusyResult);
        QVERIFY(stored > 0 && small.bytes() <= 2000);
        small.expire(t + 6 * 3600);
        QCOMPARE(small.bytes(), qint64(0));
        QCOMPARE(small.records(), 0);
    }

    // review item "counters wiped at 5000 hosts": windows end per key; many keys never wipe one that is over
    void rateCounter()
    {
        RateCounter r;
        const qint64 t = Node::now();
        for (int i = 0; i < 601; ++i) r.add("flood", t);
        for (int i = 0; i < 6000; ++i) r.add(QByteArray::number(i), t + 1);
        QCOMPARE(r.add("flood", t + 2), qint64(602));
        QCOMPARE(r.count("flood", t + 3), qint64(602));
        QCOMPARE(r.add("flood", t + 60001), qint64(1)); // a new minute
        for (int i = 0; i < 1001; ++i) r.add("x" + QByteArray::number(i), t + 130000);
        QVERIFY(r.size() < 1100);                      // the ended windows are gone
    }

    // review of fdcbe51, 1: as B, a host asking for PROBEs is cut off after 4 a minute (9.3, spec 334c62b; 20 before)
    // whatever targets it names; the counters hold a key per asking host and PROBE, not a list per request
    void proberFlood()
    {
        Router r;
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        QTRY_COMPARE_WITH_TIMEOUT(leaf->kad()->contacts(), 1, 5000);
        int ok = 0, busy = 0;
        for (int i = 0; i < 25; ++i) {
            const int got = probeAsk(leaf.get(), c, QString("127.0.%1.1:4999").arg(10 + i), i);   // a site each
            ok += got == 1;
            busy += got == 0;
        }
        QCOMPARE(ok, 4);
        QCOMPARE(busy, 21);
        QCOMPARE(r.n->probesSent(), 4);
        QVERIFY(r.n->rateKeysForTests() < 64);
    }

    // third fix round, L3: of the 60 PROBEs a minute a target site (/24) gets 15, so one network block does not
    // use up what reach tests of others need
    void proberSiteBound()
    {
        Router r;
        QList<QPointer<QuicConn>> c;
        auto f = forwarders({"127.0.0.1", "127.0.1.1", "127.0.2.1", "127.0.3.1", "127.0.4.1", "127.0.5.1"}, &c, r.contact);
        if (f.empty()) QSKIP("needs the loopback addresses 127.0.0.1 to 127.0.5.1");
        int ok = 0, busy = 0, n = 0;
        for (int h = 0; h < 5; ++h)
            for (int i = 0; i < 4; ++i, ++n) (probeAsk(f[h].get(), c[h], QString("127.0.30.%1:4999").arg(1 + n), n) == 1 ? ok : busy)++;
        QCOMPARE(ok, 15);
        QCOMPARE(busy, 5);
        QCOMPARE(probeAsk(f[5].get(), c[5], "127.0.31.1:4999", n), 1);   // another site
        QCOMPARE(r.n->probesSent(), 16);
    }

    // review of ce6f946: of the reach tests one site asks of us as B, 15 a minute, next to the 4 of a host; a host
    // past its 4 takes nothing of its site's; another site asks on
    void proberAskingSiteBound()
    {
        Router r;
        QList<QPointer<QuicConn>> c;
        auto f = forwarders({"127.0.0.1", "127.0.0.2", "127.0.0.3", "127.0.0.4", "127.0.0.5", "127.0.1.1"}, &c, r.contact);
        if (f.empty()) QSKIP("needs the loopback addresses 127.0.0.1 to 127.0.0.5 and 127.0.1.1");
        int n = 0;
        QCOMPARE(probeAsk(f[0].get(), c[0], QString("127.0.%1.1:4999").arg(40 + n), n), 1);
        ++n;
        int ok = 1, busy = 0;
        for (int i = 0; i < 6; ++i, ++n) (probeAsk(f[0].get(), c[0], QString("127.0.%1.1:4999").arg(40 + n), n) == 1 ? ok : busy)++;
        QCOMPARE(ok, 4);                               // the host's 4; its 3 more count for nothing
        for (int h = 1; h < 5; ++h)
            for (int i = 0; i < 4; ++i, ++n) (probeAsk(f[h].get(), c[h], QString("127.0.%1.1:4999").arg(40 + n), n) == 1 ? ok : busy)++;
        QCOMPARE(ok, 15);
        QCOMPARE(busy, 3 + 5);
        QCOMPARE(probeAsk(f[5].get(), c[5], QString("127.0.%1.1:4999").arg(40 + n), n), 1);
    }

    // spec 334c62b, 9.3 step 2: a ReachTest with only one of target_id and target_ep is MALFORMED
    void reachTestHalfTarget()
    {
        Router r;
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        ReachTestMsg f;
        f.targetEp = Endpoint::parse("127.0.9.9:4999").wire();
        f.nonce = 7;
        Asked a = ask(leaf.get(), c, Msg::ReachTest, f.encode());
        ErrorMsg e;
        QVERIFY(a.type == int(Msg::Error) && e.parse(a.body));
        QCOMPARE(e.code, Err::Malformed);
        f.targetEp.clear();
        f.targetId = randomBytes(16);
        a = ask(leaf.get(), c, Msg::ReachTest, f.encode());
        QVERIFY(a.type == int(Msg::Error) && e.parse(a.body));
        QCOMPARE(e.code, Err::Malformed);
        QCOMPARE(r.n->probesSent(), 0);
    }

    // review of fdcbe51, 2: records are counted, not requests; bounds and OLDER cost no signature check; the
    // checks of a minute are bounded over all hosts; FULL only for a valid record
    void signatureChecksLast()
    {
        Router r;
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        RecordStore *s = r.n->kad()->records();
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        const auto store = [&](int n, int first) {
            KadRequestMsg kw;
            kw.kind = int(Kind::Keyword);
            kw.target = keywordTarget("commonword");
            kw.store.emplace();
            kw.store->signer = id->publicKey();
            for (int i = 0; i < n; ++i)
                kw.store->files << keywordRecord(*id, "commonword", randomBytes(32), QString("commonword %1.dat").arg(first + i), t + 3600);
            const Asked a = ask(leaf.get(), c, Msg::KadRequest, kw.encode());
            KadAnswerMsg x;
            if (a.type != int(Msg::KadAnswer) || !x.parse(a.body)) return QList<quint64>();
            return x.results;
        };
        r.n->kad()->maxRecordsPerHost = 5;
        QCOMPARE(store(4, 0), QList<quint64>(4, quint64(Stored)));
        QCOMPARE(s->verified(), 4);
        QCOMPARE(store(2, 10), QList<quint64>(2, quint64(BusyResult)));   // 6 records this minute
        QCOMPARE(s->verified(), 4);                    // and none checked
        // in the store itself
        RecordStore m(false);
        int allowed = 100;
        m.mayVerify = [&](const QByteArray &) { return allowed-- > 0; };
        const QByteArray target = keywordTarget("commonword"), root = randomBytes(32);
        const SignedMsg rec = keywordRecord(*id, "commonword", root, "commonword x.dat", t + 3600);
        QCOMPARE(m.putKeyword(target, 0, rec, id->publicKey(), site(1), t), Stored);
        QCOMPARE(m.verified(), 1);
        QCOMPARE(m.putKeyword(target, 0, rec, id->publicKey(), site(1), t), Older);   // byte for byte again
        QCOMPARE(m.verified(), 1);
        m.filesPerSite = 1;                            // site 1 has its file: another one is over the bound
        const auto other = Identity::generate();
        QCOMPARE(m.putKeyword(target, 0, keywordRecord(*other, "commonword", randomBytes(32), "commonword y.dat", t + 3600),
                              other->publicKey(), site(1), t),
                 Rejected);
        QCOMPARE(m.verified(), 1);
        SignedMsg bad = keywordRecord(*other, "commonword", randomBytes(32), "commonword z.dat", t + 3600);
        bad.sigs[0].sig[5] = char(bad.sigs[0].sig[5] ^ 1);
        QCOMPARE(m.putKeyword(target, 0, bad, other->publicKey(), site(2), t), Rejected);
        QCOMPARE(m.verified(), 2);
        m.levelSize = 1;                               // full: a bad record gets no FULL and sets no spill
        QCOMPARE(m.putKeyword(target, 0, bad, other->publicKey(), site(2), t), Rejected);
        QVERIFY(!m.spill(target, int(Kind::Keyword), t));
        allowed = 0;                                   // the checks of this minute are used up
        QCOMPARE(m.putKeyword(target, 0, keywordRecord(*other, "commonword", randomBytes(32), "commonword w.dat", t + 3600),
                              other->publicKey(), site(3), t),
                 BusyResult);
        QCOMPARE(m.verified(), 3);
        // the router bounds checks over all hosts by itself
        r.n->kad()->maxRecordsPerHost = 1000;
        r.n->kad()->maxVerifies = 0;
        QCOMPARE(store(1, 20), QList<quint64>({quint64(BusyResult)}));
    }

    // review of 446d319, 3: each host its share of the signature checks, so a few hosts cannot use them all;
    // a host that sends 3 bad signatures in a minute stores nothing for 10 minutes
    void signatureChecksPerHost()
    {
        Router r;
        auto l1 = leafNode(), l2 = leafNode(false, QHostAddress("127.0.1.1"));    // another host
        if (!l2) QSKIP("needs the loopback address 127.0.1.1");
        QPointer<QuicConn> c1 = connectTo(l1.get(), r.contact), c2 = connectTo(l2.get(), r.contact);
        QVERIFY(c1 && c2);
        Kad *k = r.n->kad();
        QCOMPARE(k->verifiesPerHost(), 3000 / 8);
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        int named = 0;
        const auto store = [&](Node *leaf, QuicConn *c, int n, bool bad, int *error = nullptr) {
            KadRequestMsg kw;
            kw.kind = int(Kind::Keyword);
            kw.target = keywordTarget("commonword");
            kw.store.emplace();
            kw.store->signer = id->publicKey();
            for (int i = 0; i < n; ++i) {
                SignedMsg rec = keywordRecord(*id, "commonword", randomBytes(32), QString("commonword %1.dat").arg(named++), t + 3600);
                if (bad) rec.sigs[0].sig[5] = char(rec.sigs[0].sig[5] ^ 1);
                kw.store->files << rec;
            }
            const Asked a = ask(leaf, c, Msg::KadRequest, kw.encode());
            KadAnswerMsg x;
            ErrorMsg e;
            if (error) *error = a.type == int(Msg::Error) && e.parse(a.body) ? int(e.code) : -1;
            if (a.type != int(Msg::KadAnswer) || !x.parse(a.body)) return QList<quint64>();
            return x.results;
        };
        k->maxVerifiesPerHost = 3;
        QCOMPARE(store(l1.get(), c1, 4, false), QList<quint64>({Stored, Stored, Stored, BusyResult}));
        QCOMPARE(store(l2.get(), c2, 2, false), QList<quint64>(2, quint64(Stored)));   // the other host has its own
        k->maxVerifiesPerHost = 100;
        QCOMPARE(store(l2.get(), c2, 2, true), QList<quint64>(2, quint64(Rejected)));
        QCOMPARE(store(l2.get(), c2, 1, false), QList<quint64>({Stored}));             // two bad: not yet
        QCOMPARE(store(l2.get(), c2, 1, true), QList<quint64>({Rejected}));
        QVERIFY(k->storesBlockedFor(groupKey(Endpoint{QByteArray::fromHex("7f000101"), 1}, Group::Host), l2->id()) > 9 * 60000);
        QCOMPARE(k->storesBlockedFor(groupKey(Endpoint{QByteArray::fromHex("7f000001"), 1}, Group::Host), l1->id()), qint64(0));
        int error = 0;
        QVERIFY(store(l2.get(), c2, 1, false, &error).isEmpty());                      // the third: blocked
        QCOMPARE(error, int(Err::Busy));
        QCOMPARE(store(l1.get(), c1, 1, false), QList<quint64>({Stored}));             // the other host is not
        // third audit, N6: nor another node at the same address (a carrier NAT): its store is answered, not refused
        // whole. Review of 0862668, Low 3: but that address sent 3 bad signatures, so under any node ID it has a 16th
        // of a host's checks for 10 min (here 6 a minute, all 6 used), the other host keeps its 100
        auto l3 = leafNode(false, QHostAddress("127.0.1.1"));
        QPointer<QuicConn> c3 = connectTo(l3.get(), r.contact);
        QVERIFY(c3);
        QCOMPARE(store(l3.get(), c3, 1, false), QList<quint64>({BusyResult}));
        QCOMPARE(store(l1.get(), c1, 4, false), QList<quint64>(4, quint64(Stored)));
    }

    // review of fdcbe51, 3: the bytes of record answers follow the upload limit, in all and per host; contacts
    // are answered whatever records took; the total of the last minute is kept as answers go
    void answerBudget()
    {
        Router r;
        Kad *k = r.n->kad();
        QCOMPARE(k->answerBytesPerMinute(), qint64(4 * 1024 * 1024));    // no limit: a modest amount
        int limit = 100 * 1024;
        k->upLimit = [&] { return limit; };
        QCOMPARE(k->answerBytesPerMinute(), qint64(100 * 1024 * 60 / 5)); // a fifth of the limit
        QCOMPARE(k->answerBytesPerHost(), qint64(100 * 1024 * 60 / 5 / 8));
        limit = 2 * 1024;
        QCOMPARE(k->answerBytesPerMinute(), qint64(256 * 1024));          // the least
        QCOMPARE(k->answerBytesPerHost(), qint64(64 * 1024));
        auto l1 = leafNode(), l2 = leafNode(false, QHostAddress("127.0.1.1"));    // another host
        if (!l2) QSKIP("needs the loopback address 127.0.1.1");
        QPointer<QuicConn> c1 = connectTo(l1.get(), r.contact), c2 = connectTo(l2.get(), r.contact);
        QVERIFY(c1 && c2);
        KadRequestMsg find;
        find.kind = int(Kind::Source);
        find.target = randomBytes(16);
        find.search.emplace();
        KadRequestMsg route = find;
        route.search.reset();
        const qint64 before = k->answeredBytes();
        Asked a = ask(l1.get(), c1, Msg::KadRequest, find.encode());
        QCOMPARE(a.type, int(Msg::KadAnswer));
        QCOMPARE(k->answeredBytes() - before, qint64(a.body.size()));
        k->maxAnswerBytesPerHost = 1;                  // the first host has had its share
        QCOMPARE(ask(l1.get(), c1, Msg::KadRequest, find.encode()).type, int(Msg::Error));
        QCOMPARE(ask(l1.get(), c1, Msg::KadRequest, route.encode()).type, int(Msg::KadAnswer));   // routing goes on
        QCOMPARE(ask(l2.get(), c2, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));    // another host too
        k->maxAnswerBytes = k->answeredBytes();        // and all of them
        QCOMPARE(ask(l2.get(), c2, Msg::KadRequest, find.encode()).type, int(Msg::Error));
        QCOMPARE(ask(l2.get(), c2, Msg::KadRequest, route.encode()).type, int(Msg::KadAnswer));
    }

    // review of fdcbe51, 6 (store rule 2): a record that takes its own site's place leaves that site's count
    // of files as it was, so it is not REJECTED at the site's bound
    void ruleTwoAtTheSiteBound()
    {
        RecordStore s(false);
        s.filesPerSite = 1;
        s.maxPerSite = 1;
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const QByteArray target = keywordTarget("commonword"), root = randomBytes(32);
        const auto p0 = Identity::generate(), p1 = Identity::generate();
        QCOMPARE(s.putKeyword(target, 0, keywordRecord(*p0, "commonword", root, "commonword x.dat", t + 3600), p0->publicKey(), site(1), t),
                 Stored);
        QCOMPARE(s.putKeyword(target, 0, keywordRecord(*p1, "commonword", root, "commonword x.dat", t + 3600), p1->publicKey(), site(1), t),
                 Stored);
        QCOMPARE(s.records(), 1);
        KadAnswerMsg a;
        s.findFiles(target, {}, &a, t);
        QCOMPARE(a.keys, QList<QByteArray>({p1->publicKey()}));
    }

    // review of fdcbe51, 7: what the store counts is what the records take in the heap; a desktop router keeps
    // a few tens of MiB at most
    void storeMemory()
    {
        Router r;
        QVERIFY(r.n->kad()->records()->maxBytes <= 32 * 1024 * 1024);
        QVERIFY(r.n->kad()->records()->maxRecords <= 100000);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
        // records as they come in Stores, each with its own bytes: one keyword with 1000 files and 300 keywords
        // with 10, sources of 2000 files (two each)
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        QList<QByteArray> files;
        for (int i = 0; i < 2000; ++i) files << randomBytes(16);
        RecordStore s(false);
        s.filesPerKey = 100000;
        s.maxPerHost = s.maxPerSite = 1000000;
        const auto heapNow = [] { return qint64(mallinfo2().uordblks); };
        const qint64 before = heapNow();
        for (int i = 0; i < 4000; ++i) {
            QString w = QStringLiteral("alpha");
            for (int k = i < 1000 ? 0 : i % 300 + 1; k > 0; k /= 26) w += QChar('a' + k % 26);
            const SignedMsg rec = keywordRecord(*id, w, randomBytes(32), QString("%1 file number %2 of the test.mkv").arg(w).arg(i), t + 3600);
            const QByteArray key(id->publicKey().constData(), 32);
            QCOMPARE(s.putKeyword(keywordTarget(w), 0, rec, key, site(i % 200, 1 + i / 200), t), Stored);
        }
        PeerRec p;
        for (int i = 0; i < 4000; ++i) {
            p.ep4 = site(i % 200, 1 + i / 200).wire();
            QCOMPARE(s.putSource(files[i % 2000], randomBytes(16), p, QString("file name %1.mkv").arg(i), site(i % 200, 1 + i / 200), t),
                     Stored);
        }
        const qint64 used = heapNow() - before;
        qInfo() << "heap" << used << "counted" << s.bytes() << "records" << s.records();
        QVERIFY2(s.bytes() >= used * 8 / 10 && s.bytes() <= used * 13 / 10,
                 qPrintable(QString("counted %1, heap %2").arg(s.bytes()).arg(used)));
#endif
    }

    // review of fdcbe51, 8: a router whose role changes stores its Peer record again (addressChanged), when it
    // gains the role as when it loses it
    void roleChangeRepublishes()
    {
        Router r;
        QSignalSpy changed(r.n.get(), &Node::addressChanged);
        QVERIFY(r.n->actsAsRouter());
        QTRY_COMPARE_WITH_TIMEOUT(changed.size(), 1, 5000);          // it became a router
        r.n->setClosedForTests(true);
        QTRY_COMPARE_WITH_TIMEOUT(changed.size(), 2, 5000);
        r.n->setClosedForTests(false);
        QTRY_COMPARE_WITH_TIMEOUT(changed.size(), 3, 5000);
    }

    // review of fdcbe51, 8: a reach test without PROBE brings the next one forward, so a router that lost its
    // open port knows it within minutes; a router tests itself every 20 min, not every hour
    void failedReachTestComesBackSoon()
    {
        Node::Options o;
        o.network = kNet;
        o.testAnyAddress = true;
        o.router = true;
        Node n(Identity::generate(), o);
        auto *ns = new QUdpSocket;
        QVERIFY(ns->bind(QHostAddress::LocalHost, 0));
        n.start(ns);
        Router b, forwarder;
        forwarder.n->kad()->insertForTests(b.contact);           // the prober it asks
        QPointer<QuicConn> c;
        n.reach(PeerAddr{forwarder.n->id(), forwarder.n->adopted(), {}}, [&](QuicConn *x) { c = x; });
        QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(n.actsAsRouter(), 5000);
        n.dropProbesForTests(true);                    // a NAT drops what nobody asked for now
        n.askReachTestForTests();
        QVERIFY(n.nextReachTestIn() > 15 * 60000 && n.nextReachTestIn() <= 20 * 60000);
        QTRY_VERIFY_WITH_TIMEOUT(b.n->probesSent() == 1, 10000);
        // the next test in 5 min (spec 334c62b; 1 min before)
        QTRY_VERIFY_WITH_TIMEOUT(n.nextReachTestIn() <= 5 * 60000, 10000);
        QVERIFY(n.nextReachTestIn() > 4 * 60000);
    }

    // second audit, bug 4 (9.2 "Testing again"): two tests in a row without PROBE end `open` also when it rested
    // on unasked connections, unless such connections arrived since the first of the two. Bug 10: a test no
    // prober was asked for leaves nothing behind
    void lostReachabilityDespiteOldUnasked()
    {
        for (const bool between : {false, true}) {
            Node::Options o;
            o.network = kNet;
            o.testAnyAddress = true;
            o.router = true;
            Node n(Identity::generate(), o);
            auto *ns = new QUdpSocket;
            QVERIFY(ns->bind(QHostAddress::LocalHost, 0));
            n.start(ns);
            Router b, forwarder;
            forwarder.n->kad()->insertForTests(b.contact);
            QPointer<QuicConn> c;
            n.reach(PeerAddr{forwarder.n->id(), forwarder.n->adopted(), {}}, [&](QuicConn *x) { c = x; });
            QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
            n.unaskedForTests("site one");
            n.unaskedForTests("site two");
            QVERIFY(n.openEvidence());                 // (nat() is open anyway at a local address of a named network)
            QTest::qWait(20);
            n.dropProbesForTests(true);
            n.askReachTestForTests();
            QTRY_VERIFY_WITH_TIMEOUT(b.n->probesSent() == 1, 10000);
            QTRY_COMPARE_WITH_TIMEOUT(n.pendingTestsForTests(), 0, 8000);     // its 5 s are over
            QVERIFY(n.openEvidence());                                        // one test decides nothing
            if (between) {                                                    // came after the first test
                n.unaskedForTests("site three");
                n.unaskedForTests("site four");
            }
            // the second test through another peer (one host asks one test a minute of a peer, 9.3); that peer is
            // connected to B itself, which does not keep it from asking B (bug 9)
            Router other;
            other.n->kad()->insertForTests(b.contact);
            QPointer<QuicConn> ob;
            other.n->reach(PeerAddr{b.n->id(), b.n->adopted(), {}}, [&](QuicConn *x) { ob = x; });
            QTRY_VERIFY_WITH_TIMEOUT(ob && ob->isReady(), 10000);
            c->close(CloseNormal);
            QPointer<QuicConn> c2;
            n.reach(PeerAddr{other.n->id(), other.n->adopted(), {}}, [&](QuicConn *x) { c2 = x; });
            QTRY_VERIFY_WITH_TIMEOUT(c2 && !c, 10000);
            QTRY_VERIFY_WITH_TIMEOUT(n.session(c2) && n.session(c2)->helloDone, 5000);
            // only the connection to the other peer is asked: one its own lookups dialled (to B, say) would pick
            // another prober
            QTRY_COMPARE_WITH_TIMEOUT(n.closeDialledForTests(c2), 0, 10000);
            n.askReachTestForTests();
            QTRY_VERIFY2_WITH_TIMEOUT(b.n->probesSent() == 2, qPrintable(QString("%1 %2 %3 %4 %5 %6").arg(between).arg(b.n->probesSent()).arg(other.n->reachTestsForwarded()).arg(n.testBackoff()).arg(forwarder.n->probesSent()).arg(n.sessions())), 10000);
            QTRY_COMPARE_WITH_TIMEOUT(n.pendingTestsForTests(), 0, 8000);
            QCOMPARE(n.openEvidence(), between);
            if (!between) continue;
            // a third test without PROBE: the last two are the second and the third, so the unasked connections
            // that came between the first and the second count no more (fix round, 6). B has sent two PROBEs to
            // this host this minute (9.3), so another B sends the third, asked by a third peer that knows only it
            Router b2, third;
            third.n->kad()->insertForTests(b2.contact);
            QPointer<QuicConn> c3;
            n.reach(PeerAddr{third.n->id(), third.n->adopted(), {}}, [&](QuicConn *x) { c3 = x; });
            QTRY_VERIFY_WITH_TIMEOUT(c3 && c3->isReady(), 10000);
            c2->close(CloseNormal);
            QTRY_VERIFY_WITH_TIMEOUT(!c2 && n.session(c3) && n.session(c3)->helloDone, 10000);
            QTRY_COMPARE_WITH_TIMEOUT(n.closeDialledForTests(c3), 0, 10000);
            n.askReachTestForTests();
            QTRY_VERIFY_WITH_TIMEOUT(b.n->probesSent() + b2.n->probesSent() == 3, 10000);
            QTRY_COMPARE_WITH_TIMEOUT(n.pendingTestsForTests(), 0, 8000);
            QVERIFY(!n.openEvidence());
        }
        // a test without prober (the peer knows no router to ask): answered ok = false, nothing kept
        Node::Options o;
        o.network = kNet;
        o.testAnyAddress = true;
        Node n(Identity::generate(), o);
        auto *ns = new QUdpSocket;
        QVERIFY(ns->bind(QHostAddress::LocalHost, 0));
        n.start(ns);
        Router lone;
        QPointer<QuicConn> c;
        n.reach(PeerAddr{lone.n->id(), lone.n->adopted(), {}}, [&](QuicConn *x) { c = x; });
        QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        n.askReachTestForTests();
        QCOMPARE(n.pendingTestsForTests(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(n.pendingTestsForTests(), 0, 3000);         // at the answer, not after 15 s
    }

    // review of 446d319, 2: a node that is not open (behind a NAT) never gets a PROBE: it tests hourly as
    // before (9.2), not every minute
    void closedNodeTestsHourly()
    {
        Node::Options o;
        o.network = kNet;
        o.testAnyAddress = true;
        Node n(Identity::generate(), o);
        auto *ns = new QUdpSocket;
        QVERIFY(ns->bind(QHostAddress::LocalHost, 0));
        n.start(ns);
        n.setClosedForTests(true);
        QVERIFY(n.nat() != Node::NatOpen);
        Router b, forwarder;
        forwarder.n->kad()->insertForTests(b.contact);
        QPointer<QuicConn> c;
        n.reach(PeerAddr{forwarder.n->id(), forwarder.n->adopted(), {}}, [&](QuicConn *x) { c = x; });
        QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        n.dropProbesForTests(true);
        n.askReachTestForTests();
        QVERIFY(n.nextReachTestIn() > 55 * 60000);
        QTRY_VERIFY_WITH_TIMEOUT(b.n->probesSent() == 1, 10000);
        QTest::qWait(6000);                             // the 5 s for the PROBE are over
        QVERIFY2(n.nextReachTestIn() > 50 * 60000, qPrintable(QString::number(n.nextReachTestIn())));
    }

    // 11 with keyword-load.md 3 and 4: at an index node a full level moves a file one level down; a search
    // follows `spill` there
    void levelsAtTheIndexNode()
    {
        IndexNode index;
        index.n->kad()->records()->levelSize = 2;
        User a, b;
        QList<SharedFile> files;
        QList<QByteArray> roots;
        for (int i = 0; i < 3; ++i) {
            const QByteArray d = randomBytes(1000 + i);
            files << a.lib.add(QString("Levelword part %1.dat").arg(i), d);
            roots << mx::hash::Blake3::hash(d);
        }
        a.p->setSharedFiles(files);
        a.p->start();
        b.p->start();
        a.p->addServer(nodeLink(index.contact), {});
        b.p->addServer(nodeLink(index.contact), {});
        const auto under = [&](int level) {
            KadAnswerMsg x;
            index.n->kad()->records()->findFiles(keywordTarget("levelword", level), {}, &x, QDateTime::currentSecsSinceEpoch());
            return int(x.files.size());
        };
        QTRY_VERIFY_WITH_TIMEOUT(under(0) == 2 && under(1) == 1, 30000);
        int down = 0;
        for (const QByteArray &r : std::as_const(roots)) down += a.p->publisher()->levelOf("levelword", r) == 1;
        QCOMPARE(down, 1);
        down = 0;
        QTRY_COMPARE_WITH_TIMEOUT(b.p->status().state, ConnState::Connected, 10000);
        QSignalSpy hits(b.p.get(), &NetworkPlugin::searchHits), done(b.p.get(), &NetworkPlugin::searchDone);
        SearchQuery q;
        q.id = 5;
        q.text = "levelword";
        b.p->search(q);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 30000);
        for (const auto &h : std::as_const(hits)) down += int(h[1].value<QList<SearchHit>>().size());
        QCOMPARE(down, 3);
    }

    // [search-1] NetworkPlugin::searchFull: the search's list is full; the page on its way still counts, no further
    // page is asked of the index node (250 files under the word: 100 an answer, two more pages otherwise)
    void searchFullAsksNoFurtherPage()
    {
        IndexNode index;
        RecordStore *m = index.n->kad()->records();
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        for (int i = 0; i < 250; ++i) {
            const auto id = Identity::generate();
            QCOMPARE(m->putKeyword(keywordTarget("pageword"), 0,
                                   keywordRecord(*id, "pageword", randomBytes(32), QString("Sample Show pageword part %1.mkv").arg(i), t + 3600),
                                   id->publicKey(), site(i % 250 + 1, 1 + i / 250), t),
                     Stored);
        }
        User b;
        b.p->start();
        b.p->addServer(nodeLink(index.contact), {});
        QTRY_COMPARE_WITH_TIMEOUT(b.p->status().state, ConnState::Connected, 10000);
        QSignalSpy hits(b.p.get(), &NetworkPlugin::searchHits), done(b.p.get(), &NetworkPlugin::searchDone);
        const auto found = [&](quint32 id) {
            int n = 0;
            for (const auto &h : std::as_const(hits))
                if (h[0].toUInt() == id) n += int(h[1].value<QList<SearchHit>>().size());
            return n;
        };
        SearchQuery q;
        q.id = 6;
        q.text = "pageword";
        b.p->search(q);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 30000);
        QCOMPARE(found(6), 250);   // three pages
        q.id = 7;
        b.p->search(q);
        b.p->searchFull(q.id);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 30000);
        QCOMPARE(found(7), 100);   // the first page only
    }

    // second audit, 3: a keyword search compares the words worked out when the record was stored; it never
    // normalises a held name again
    void searchUsesStoredWords()
    {
        RecordStore s(false);
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const QByteArray target = keywordTarget("wordcache");
        for (int i = 0; i < 20; ++i) {
            const auto id = Identity::generate();
            QCOMPARE(s.putKeyword(target, 0, keywordRecord(*id, "wordcache", randomBytes(32), QString("wordcache part%1.mkv").arg(i), t + 3600),
                                  id->publicKey(), site(i + 1), t),
                     Stored);
        }
        const qint64 before = nameWordsCalls();
        QueryMsg q;
        q.all = {"nomatchword"};
        KadAnswerMsg a;
        for (int i = 0; i < 10; ++i) s.findFiles(target, q, &a, t);
        QCOMPARE(a.files.size(), 0);
        q.all = {"part7"};
        q.ext = "mkv";
        s.findFiles(target, q, &a, t);
        QCOMPARE(a.files.size(), 1);
        QCOMPARE(nameWordsCalls(), before);
    }

    // second audit, 6: a few sites cannot fill a storing node: a site holding records adds one only while it holds
    // less than a 16th of the room left (records and bytes), so a new site still finds room
    void siteShare()
    {
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        PeerRec p;
        RecordStore s(false);
        s.maxRecords = 160;
        s.maxPerSite = 40;
        s.maxPerHost = 40;
        for (int k = 1; k <= 8; ++k)
            for (int i = 0; i < 40; ++i) s.putSource(randomBytes(16), randomBytes(16), p, {}, site(k), t);
        QVERIFY2(s.records() < 160, qPrintable(QString::number(s.records())));
        QCOMPARE(s.putSource(randomBytes(16), randomBytes(16), p, {}, site(50), t), Stored);
        RecordStore b(false);                          // and in bytes
        b.maxBytes = 200 * 1024;
        for (int k = 1; k <= 8; ++k)
            for (int i = 0; i < 400; ++i) b.putSource(randomBytes(16), randomBytes(16), p, {}, site(k), t);
        QVERIFY(b.bytes() < 190 * 1024);
        QCOMPARE(b.putSource(randomBytes(16), randomBytes(16), p, {}, site(50), t), Stored);
    }

    // second audit, 5 and 10: what a router answers at its limits
    void answersAtTheLimits()
    {
        Router r;
        Kad *k = r.n->kad();
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        const auto answer = [&](const KadRequestMsg &req, KadAnswerMsg *out) {
            const Asked a = ask(leaf.get(), c, Msg::KadRequest, req.encode());
            *out = KadAnswerMsg();
            return a.type == int(Msg::KadAnswer) && out->parse(a.body) ? 0 : a.type;
        };
        KadAnswerMsg a;
        // 5: routing (contacts only) takes nothing of the answer budget
        KadRequestMsg route;
        route.kind = int(Kind::Source);
        route.target = randomBytes(16);
        const qint64 before = k->answeredBytes();
        for (int i = 0; i < 3; ++i) QCOMPARE(answer(route, &a), 0);
        QCOMPARE(k->answeredBytes(), before);
        // a source record with relays4 not a whole number of 22 B: that record REJECTED (10.3, spec 334c62b),
        // nothing of it stored
        KadRequestMsg src;
        src.kind = int(Kind::Source);
        src.target = randomBytes(16);
        src.store.emplace();
        src.store->source = PeerRec();
        src.store->source->relays4 = QByteArray(23, 'r');
        QCOMPARE(answer(src, &a), 0);
        QCOMPARE(a.results, QList<quint64>({quint64(Rejected)}));
        src.store->source->relays4.clear();
        // a KEYWORD Store: a result for each record in the order of the fields, the 256 counted over all fields
        const auto id = Identity::generate();
        KadRequestMsg kw;
        kw.kind = int(Kind::Keyword);
        kw.target = keywordTarget("fieldword");
        kw.store.emplace();
        kw.store->signer = id->publicKey();
        kw.store->source = PeerRec();
        const SignedMsg rec = keywordRecord(*id, "fieldword", randomBytes(32), "fieldword one.dat", QDateTime::currentSecsSinceEpoch() + 3600);
        for (int i = 0; i < 256; ++i) kw.store->files << rec;
        QCOMPARE(answer(kw, &a), 0);
        QCOMPARE(a.results.size(), 257);
        QCOMPARE(a.results[0], quint64(Rejected));    // the source: not of the kind
        QCOMPARE(a.results[1], quint64(Stored));
        QCOMPARE(a.results[2], quint64(Older));       // the same record again
        QCOMPARE(a.results[256], quint64(Rejected));  // the 257th record of the Store
        // records offered by all hosts in a minute: beyond, BUSY for each
        k->maxRecordsInAll = 0;
        src.target = randomBytes(16);
        QCOMPARE(answer(src, &a), 0);
        QCOMPARE(a.results, QList<quint64>({quint64(BusyResult)}));
        k->maxRecordsInAll = 30000;
        // 600 requests a minute per host: Error{BUSY} for every request (third audit, N4: not BUSY results in an
        // answer whose `responsible` is false)
        k->maxPerHost = 0;
        QCOMPARE(answer(src, &a), int(Msg::Error));
        QCOMPARE(answer(route, &a), int(Msg::Error));
    }

    // fix round, 1 and 2: a Store of very many (empty) records is answered per record (10.3: REJECTED after the
    // 256th), compressed, so the answer takes a few bytes on the wire; what one host offers beyond its own bound
    // does not count toward the bound over all hosts, so honest stores of others are still taken. The BUSY answer
    // of a host over its requests is compressed too and counts against the budget
    void storeFloodSparesOthers()
    {
        Router r;
        // three sites (a site's share of the records is not what this test is about: siteShareOfRecords)
        auto bad = leafNode(), filler = leafNode(false, QHostAddress("127.0.1.1")), other = leafNode(false, QHostAddress("127.0.2.1"));
        if (!filler || !other) QSKIP("needs the loopback addresses 127.0.1.1 and 127.0.2.1");
        QPointer<QuicConn> cb = connectTo(bad.get(), r.contact), cf = connectTo(filler.get(), r.contact),
                           co = connectTo(other.get(), r.contact);
        QVERIFY(cb && cf && co);
        Kad *k = r.n->kad();
        const Node::Frozen minute;                     // the limits "a minute": one minute however slow the machine
        k->maxRecordsInAll = 1500;                     // 600 a host: two hosts at their bound leave room for a third
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        int named = 0;
        const auto storeOf = [&](int n, int empty = 0) {
            KadRequestMsg kw;
            kw.kind = int(Kind::Keyword);
            kw.target = keywordTarget("floodword");
            kw.store.emplace();
            kw.store->signer = id->publicKey();
            for (int i = 0; i < n; ++i) {
                const QString name = QString("floodword %1.dat").arg(++named);
                kw.store->files << keywordRecord(*id, "floodword", randomBytes(32), name, t + 3600);
            }
            for (int i = 0; i < empty; ++i) kw.store->members << SignedMsg();
            return kw.encode();
        };
        const auto results = [&](Node *leaf, QuicConn *c, const QByteArray &req) {
            const Asked a = ask(leaf, c, Msg::KadRequest, req);
            QList<quint64> l;
            PbReader r(a.body);                        // field 10 of KadAnswer, read without its 4,096 bound
            while (a.type == int(Msg::KadAnswer) && r.next())
                if (r.field() == 10 && !r.packedInto(&l, 1 << 20)) return QList<quint64>();
            return l;
        };
        // 200,000 empty records (400 KB; a few hundred bytes compressed): a result each, the file STORED, the
        // rest REJECTED, in under 1,000 bytes on the wire
        const qint64 before = k->answeredBytes();
        QList<quint64> l = results(bad.get(), cb, storeOf(1, 200000));
        QCOMPARE(l.size(), 200001);
        QCOMPARE(l[0], quint64(Stored));
        QCOMPARE(l.count(quint64(Rejected)), 200000);
        QVERIFY(k->answeredBytes() - before < 1000);
        // the same host floods with Stores of 256 records; the filler stores honestly up to its bound
        const QByteArray same = storeOf(256);
        for (int i = 0; i < 10; ++i) results(bad.get(), cb, same);
        for (int i = 0; i < 3; ++i) results(filler.get(), cf, storeOf(256));
        // a third host's Store is still taken
        const QList<quint64> taken = results(other.get(), co, storeOf(256));
        QCOMPARE(taken.size(), 256);
        QCOMPARE(taken.count(quint64(BusyResult)), 0);
        QCOMPARE(taken.count(quint64(Stored)), 256);
        // the other kinds likewise: a result for each of 5,000 MEMBER records (4,096 of a field are read)
        KadRequestMsg mem;
        mem.kind = int(Kind::Member);
        mem.target = randomBytes(16);
        mem.store.emplace();
        for (int i = 0; i < 5000; ++i) mem.store->members << SignedMsg();
        QCOMPARE(results(other.get(), co, mem.encode()).size(), 5000);
        // a host over its requests a minute: Error{BUSY} (third audit, N4), nothing counted in what this node
        // answers all hosts (overLimitHostSparesOthers)
        k->maxPerHost = 0;
        const qint64 all = k->answeredBytes();
        QVERIFY(results(other.get(), co, storeOf(3)).isEmpty());
        QVERIFY(results(other.get(), co, storeOf(1, 200000)).isEmpty());
        QCOMPARE(k->answeredBytes(), all);
    }

    // second fix round, N1: a host well past its requests a minute has each further Store answered BUSY per record
    // against its own bytes only, so 15,000 one-record Stores add nothing to what this node answers all hosts,
    // and another host's search and store are still answered
    void overLimitHostSparesOthers()
    {
        Router r;
        auto bad = leafNode(), other = leafNode(false, QHostAddress("127.0.1.1"));
        if (!other) QSKIP("needs the loopback address 127.0.1.1");
        QPointer<QuicConn> cb = connectTo(bad.get(), r.contact), co = connectTo(other.get(), r.contact);
        QVERIFY(cb && co);
        Kad *k = r.n->kad();
        const Node::Frozen minute;                     // the limits "a minute": one minute however slow the machine
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        const QMap<int, int> types = flood(bad.get(), cb, keywordStore(*id, "overword", 1, t + 3600), 15000);
        QString seen;
        for (auto it = types.constBegin(); it != types.constEnd(); ++it) seen += QString(" %1:%2").arg(it.key()).arg(it.value());
        QVERIFY2(types.value(int(Msg::KadAnswer)) + types.value(int(Msg::Error)) == 15000, qPrintable(seen));
        QVERIFY(types.value(int(Msg::Error)) > 14000);               // third audit, N4: Error{BUSY} past its requests
        KadRequestMsg find;
        find.kind = int(Kind::Keyword);
        find.target = keywordTarget("overword");
        find.search.emplace();
        QCOMPARE(ask(other.get(), co, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));
        QCOMPARE(resultsOf(ask(other.get(), co, Msg::KadRequest, keywordStore(*id, "otherword", 2, t + 3600))),
                 QList<quint64>(2, quint64(Stored)));
        QVERIFY2(k->answersCounted() <= k->maxPerHost + 2, qPrintable(QString::number(k->answersCounted())));
    }

    // second fix round, N1 and N4: of the answers about records a minute a host has an eighth and a site a
    // quarter, on every path, so no host and no site of many hosts fills them for the others
    void answerSharesPerHostAndSite()
    {
        Router r;
        auto a = leafNode(), b = leafNode(false, QHostAddress("127.0.0.2")), c = leafNode(false, QHostAddress("127.0.0.3")),
             d = leafNode(false, QHostAddress("127.0.1.1"));
        if (!b || !c || !d) QSKIP("needs the loopback addresses 127.0.0.2, 127.0.0.3 and 127.0.1.1");
        QPointer<QuicConn> ca = connectTo(a.get(), r.contact), cb = connectTo(b.get(), r.contact), cc = connectTo(c.get(), r.contact),
                           cd = connectTo(d.get(), r.contact);
        QVERIFY(ca && cb && cc && cd);
        Kad *k = r.n->kad();
        const Node::Frozen minute;                     // the limits "a minute": one minute however slow the machine
        k->maxAnswers = 80;                            // a host 10 a minute, a site 20
        KadRequestMsg find;
        find.kind = int(Kind::Source);
        find.target = randomBytes(16);
        find.search.emplace();
        const auto type = [&](Node *n, QuicConn *x) { return ask(n, x, Msg::KadRequest, find.encode()).type; };
        for (int i = 0; i < 10; ++i) QCOMPARE(type(a.get(), ca), int(Msg::KadAnswer));
        QCOMPARE(type(a.get(), ca), int(Msg::Error));                // the host's eighth
        for (int i = 0; i < 10; ++i) QCOMPARE(type(b.get(), cb), int(Msg::KadAnswer));
        QCOMPARE(type(c.get(), cc), int(Msg::Error));                // the site's quarter: a host that asked nothing
        QCOMPARE(type(d.get(), cd), int(Msg::KadAnswer));            // another site
        QCOMPARE(k->answersCounted(), 21);
    }

    // third audit, N1, their arithmetic: of 640 answers a minute a host has 80 and a site 160, so 8 hosts in 4 sites
    // filled them all and a light user's search was refused; the last quarter is now kept for light hosts (under
    // 10 up to now). Likewise the signature checks (640, a host 80). Each of the 8 stores 100 records and asks until
    // refused; a host of a fifth site is still answered, and its record checked
    void reserveForLightHosts()
    {
        Router r;
        std::vector<std::unique_ptr<Node>> heavy;
        for (int s = 0; s < 4; ++s)
            for (int h = 1; h <= 2; ++h) {
                heavy.push_back(leafNode(false, QHostAddress(QString("127.0.%1.%2").arg(s + 10).arg(h))));
                if (!heavy.back()) QSKIP("needs the loopback addresses 127.0.10.1 to 127.0.14.1");
            }
        auto light = leafNode(false, QHostAddress("127.0.14.1"));
        if (!light) QSKIP("needs the loopback address 127.0.14.1");
        QList<QPointer<QuicConn>> cs;
        for (auto &n : heavy) cs << connectTo(n.get(), r.contact);
        QPointer<QuicConn> cl = connectTo(light.get(), r.contact);
        for (const auto &c : std::as_const(cs)) QVERIFY(c);
        QVERIFY(cl);
        Kad *k = r.n->kad();
        const Node::Frozen minute;                     // the limits "a minute": one minute however slow the machine
        k->maxAnswers = 640;
        k->maxVerifies = 640;
        k->maxVerifiesPerHost = 80;
        KadRequestMsg find;
        find.kind = int(Kind::Source);
        find.target = randomBytes(16);
        find.search.emplace();
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        int answered = 0, stored = 0;
        for (int i = 0; i < 8; ++i)
            stored += int(resultsOf(ask(heavy[i].get(), cs[i], Msg::KadRequest, keywordStore(*id, "lightword", 100, t + 3600))).count(quint64(Stored)));
        for (int i = 0; i < 8; ++i)
            while (ask(heavy[i].get(), cs[i], Msg::KadRequest, find.encode()).type == int(Msg::KadAnswer)) ++answered;
        QVERIFY2(stored <= 500, qPrintable(QString::number(stored)));       // 6 hosts' worth and two light ones
        QVERIFY2(answered + 8 <= 500, qPrintable(QString::number(answered)));
        QCOMPARE(ask(light.get(), cl, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));
        QCOMPARE(resultsOf(ask(light.get(), cl, Msg::KadRequest, keywordStore(*id, "lightword", 1, t + 3600))), QList<quint64>({Stored}));
    }

    // third audit, N3: a keyword search pays for every record it looks at, matching or not; past the host's bound a
    // minute (here 50 records) its searches are Error{BUSY}, another host's are not
    void keywordScanBudget()
    {
        Router r;
        auto a = leafNode(), b = leafNode(false, QHostAddress("127.0.1.1"));
        if (!b) QSKIP("needs the loopback address 127.0.1.1");
        QPointer<QuicConn> ca = connectTo(a.get(), r.contact), cb = connectTo(b.get(), r.contact);
        QVERIFY(ca && cb);
        Kad *k = r.n->kad();
        const Node::Frozen minute;                     // the limits "a minute": one minute however slow the machine
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        QCOMPARE(resultsOf(ask(a.get(), ca, Msg::KadRequest, keywordStore(*id, "scanword", 30, t + 3600))).count(quint64(Stored)), 30);
        k->maxScanPerHost = 50;
        KadRequestMsg find;
        find.kind = int(Kind::Keyword);
        find.target = keywordTarget("scanword");
        find.search.emplace();
        find.search->all = QStringList{"nomatch"};
        QCOMPARE(ask(a.get(), ca, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));   // 30 looked at
        QCOMPARE(ask(a.get(), ca, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));   // 60
        QCOMPARE(ask(a.get(), ca, Msg::KadRequest, find.encode()).type, int(Msg::Error));
        QCOMPARE(ask(b.get(), cb, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));
    }

    // review of 0862668, M-2 (the reviewer's experiment B): 8 hosts of one /24 search until refused; their site takes
    // at most a quarter of the scan budget (here 100 of 400 records), so a search from another site is answered
    void scanBudgetSiteShare()
    {
        Router r;
        auto a = leafNode();
        std::vector<std::unique_ptr<Node>> hs;
        for (int h = 1; h <= 8; ++h) {
            hs.push_back(leafNode(false, QHostAddress(QString("127.0.20.%1").arg(h))));
            if (!hs.back()) QSKIP("needs 127.0.20.x");
        }
        auto other = leafNode(false, QHostAddress("127.0.30.1"));
        QVERIFY(other);
        QPointer<QuicConn> ca = connectTo(a.get(), r.contact);
        QList<QPointer<QuicConn>> cs;
        for (auto &n : hs) cs << connectTo(n.get(), r.contact);
        QPointer<QuicConn> co = connectTo(other.get(), r.contact);
        QVERIFY(ca && co);
        Kad *k = r.n->kad();
        const Node::Frozen minute;                     // the limits "a minute": one minute however slow the machine
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        QCOMPARE(resultsOf(ask(a.get(), ca, Msg::KadRequest, keywordStore(*id, "scanword", 30, t + 3600))).count(quint64(Stored)), 30);
        k->maxScanPerHost = 50;
        KadRequestMsg find;
        find.kind = int(Kind::Keyword);
        find.target = keywordTarget("scanword");
        find.search.emplace();
        find.search->all = QStringList{"nomatch"};
        int answered = 0;
        for (int i = 0; i < 8; ++i)
            while (ask(hs[i].get(), cs[i], Msg::KadRequest, find.encode()).type == int(Msg::KadAnswer)) ++answered;
        QVERIFY2(answered <= 4, qPrintable(QString::number(answered)));   // 100 records for the site: 4 searches of 30
        KadRequestMsg honest = find;
        honest.search->all = QStringList{};
        QCOMPARE(ask(other.get(), co, Msg::KadRequest, honest.encode()).type, int(Msg::KadAnswer));
    }

    // review of 0862668, M-2: the last quarter of the scan budget is kept for light hosts. 8 hosts in 4 sites search
    // until refused (each site its quarter: all of the 400 without the reserve); a host of a fifth site still searches
    void scanBudgetReserve()
    {
        Router r;
        auto a = leafNode();
        std::vector<std::unique_ptr<Node>> hs;
        for (int s = 0; s < 4; ++s)
            for (int h = 1; h <= 2; ++h) {
                hs.push_back(leafNode(false, QHostAddress(QString("127.0.%1.%2").arg(40 + s).arg(h))));
                if (!hs.back()) QSKIP("needs 127.0.4x.x");
            }
        auto light = leafNode(false, QHostAddress("127.0.50.1"));
        QVERIFY(light);
        QPointer<QuicConn> ca = connectTo(a.get(), r.contact);
        QList<QPointer<QuicConn>> cs;
        for (auto &n : hs) cs << connectTo(n.get(), r.contact);
        QPointer<QuicConn> cl = connectTo(light.get(), r.contact);
        QVERIFY(ca && cl);
        Kad *k = r.n->kad();
        const Node::Frozen minute;                     // the limits "a minute": one minute however slow the machine
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        QCOMPARE(resultsOf(ask(a.get(), ca, Msg::KadRequest, keywordStore(*id, "scanword", 30, t + 3600))).count(quint64(Stored)), 30);
        k->maxScanPerHost = 50;
        KadRequestMsg find;
        find.kind = int(Kind::Keyword);
        find.target = keywordTarget("scanword");
        find.search.emplace();
        find.search->all = QStringList{"nomatch"};
        int answered = 0;
        for (int i = 0; i < 8; ++i)
            while (ask(hs[i].get(), cs[i], Msg::KadRequest, find.encode()).type == int(Msg::KadAnswer)) ++answered;
        QVERIFY2(answered <= 12, qPrintable(QString::number(answered)));   // 300 records and one search of the reserve
        QCOMPARE(ask(light.get(), cl, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));
    }

    // third audit, N3, measured (MX_ED3K_SCAN_BENCH=1): 100,000 files of 3 records each under one word; the time of a
    // search that matches nothing, and what 300 such searches of one host a minute cost before and after the bound
    void keywordScanMeasured()
    {
        if (qEnvironmentVariableIsEmpty("MX_ED3K_SCAN_BENCH")) QSKIP("a measurement: MX_ED3K_SCAN_BENCH=1");
        RecordStore s(false);
        s.filesPerKey = s.filesPerSite = 1000000;
        s.maxPerHost = s.maxPerSite = s.maxRecords = 10000000;
        s.maxBytes = qint64(8) << 30;
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const QByteArray target = keywordTarget("benchword");
        const auto k1 = Identity::generate(), k2 = Identity::generate(), k3 = Identity::generate();
        for (int i = 0; i < 100000; ++i) {
            const QByteArray root = randomBytes(32);
            const QString name = QString("benchword %1.dat").arg(i);
            int j = 0;
            for (const auto *k : {k1.get(), k2.get(), k3.get()})
                QCOMPARE(s.putKeyword(target, 0, keywordRecord(*k, "benchword", root, name, t + 3600), k->publicKey(), site(++j, 1 + i % 200), t), Stored);
        }
        QueryMsg q;
        q.all = QStringList{"nomatch"};
        QElapsedTimer e;
        e.start();
        qint64 examined = 0;
        for (int i = 0; i < 10; ++i) {
            KadAnswerMsg a;
            s.findFiles(target, q, &a, t, &examined);
        }
        const double ms = e.nsecsElapsed() / 1e7;
        qInfo("one search: %.1f ms over %lld records; 300 a minute: %.1f s; bounded at 10,000,000 records (index node): %lld searches, %.1f s",
              ms, examined / 10, 300 * ms / 1000, 10000000 / (examined / 10) + 1, (10000000 / (examined / 10) + 1) * ms / 1000);
    }

    // third audit, N5: a request refused without work (a search over the requests per kind, a store of a blocked
    // node, records MALFORMED at step 3) takes no place in the answers of the minute
    void refusedTakesNoAnswer()
    {
        Router r;
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        Kad *k = r.n->kad();
        KadRequestMsg find;
        find.kind = int(Kind::Source);
        find.target = randomBytes(16);
        find.search.emplace();
        QCOMPARE(ask(leaf.get(), c, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));
        const int counted = k->answersCounted();
        k->maxPerKind = 0;
        QCOMPARE(ask(leaf.get(), c, Msg::KadRequest, find.encode()).type, int(Msg::Error));
        QCOMPARE(k->answersCounted(), counted);
        k->maxPerKind = 300;
        KadRequestMsg mem;                              // a MEMBER store with an empty record: MALFORMED at step 3
        mem.kind = int(Kind::Member);
        mem.target = randomBytes(16);
        mem.store.emplace();
        QCOMPARE(ask(leaf.get(), c, Msg::KadRequest, mem.encode()).type, int(Msg::Error));
        QCOMPARE(k->answersCounted(), counted);
        // review of 0862668, Low 5: nor do requests admit() refuses count among the host's requests of the kind
        k->maxPerKind = 3;
        k->maxAnswers = 0;
        for (int i = 0; i < 5; ++i) QCOMPARE(ask(leaf.get(), c, Msg::KadRequest, find.encode()).type, int(Msg::Error));
        k->maxAnswers = 12000;
        QCOMPARE(ask(leaf.get(), c, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));
    }

    // second fix round, N1 and N4: likewise a site's quarter of the answer bytes and of the signature checks a
    // minute (never less than one host's share)
    void siteSharesOfBytesAndChecks()
    {
        Router r;
        auto a = leafNode(), b = leafNode(false, QHostAddress("127.0.0.2")), c = leafNode(false, QHostAddress("127.0.0.3")),
             d = leafNode(false, QHostAddress("127.0.1.1"));
        if (!b || !c || !d) QSKIP("needs the loopback addresses 127.0.0.2, 127.0.0.3 and 127.0.1.1");
        QPointer<QuicConn> ca = connectTo(a.get(), r.contact), cb = connectTo(b.get(), r.contact), cc = connectTo(c.get(), r.contact),
                           cd = connectTo(d.get(), r.contact);
        QVERIFY(ca && cb && cc && cd);
        Kad *k = r.n->kad();
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        // checks: a host 10, a site 25 (never less than two hosts)
        k->maxVerifiesPerHost = 10;
        k->maxVerifies = 100;
        QCOMPARE(k->verifiesPerSite(), 25);
        const auto store = [&](Node *n, QuicConn *x, const QString &word) {
            return resultsOf(ask(n, x, Msg::KadRequest, keywordStore(*id, word, 10, t + 3600)));
        };
        QCOMPARE(store(a.get(), ca, "checkword").count(quint64(Stored)), 10);
        QCOMPARE(store(b.get(), cb, "checkword").count(quint64(Stored)), 10);
        const QList<quint64> third = store(c.get(), cc, "checkword");
        QCOMPARE(third.count(quint64(Stored)), 5);                   // the site's 25
        QCOMPARE(third.count(quint64(BusyResult)), 5);
        QCOMPARE(store(d.get(), cd, "checkword").count(quint64(Stored)), 10);   // another site
        // bytes: a host 60, a site 140
        k->maxAnswerBytesPerHost = 60;
        k->maxAnswerBytes = 560;
        QCOMPARE(k->answerBytesPerSite(), qint64(140));
        KadRequestMsg find;
        find.kind = int(Kind::Source);
        find.target = randomBytes(16);
        find.search.emplace();
        const auto until = [&](Node *n, QuicConn *x) {
            int answered = 0;
            while (answered < 200 && ask(n, x, Msg::KadRequest, find.encode()).type == int(Msg::KadAnswer)) ++answered;
            return answered;
        };
        const Endpoint ec = Endpoint::from(QHostAddress("127.0.0.3"), 1);
        QVERIFY(until(a.get(), ca) < 200);
        QVERIFY(until(b.get(), cb) < 200);
        QVERIFY(until(c.get(), cc) < 200);
        QVERIFY2(k->answeredBytesTo(ec) < 60, qPrintable(QString::number(k->answeredBytesTo(ec))));   // its site's bytes
        QCOMPARE(ask(d.get(), cd, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));
    }

    // third fix round, M1 (10.3 step 3): a request of kind NONE with a search or a store is answered with
    // contacts only, as routing, and never counted as an answer about records: 20 hosts of one site asking so
    // for a target this node is responsible for take nothing from another site's search and store
    void kindNoneIsRouting()
    {
        Router r;
        auto other = leafNode(false, QHostAddress("127.0.1.1"));
        if (!other) QSKIP("needs the loopback address 127.0.1.1");
        QPointer<QuicConn> co = connectTo(other.get(), r.contact);
        QVERIFY(co);
        Kad *k = r.n->kad();
        k->maxAnswers = 2000;                          // 20 hosts of 100 answers fill it, were they counted
        KadRequestMsg none;
        none.kind = int(Kind::None);
        none.target = randomBytes(16);
        none.search.emplace();
        std::vector<std::unique_ptr<Node>> leaves;
        for (int h = 0; h < 20; ++h) {
            leaves.push_back(leafNode(false, QHostAddress(QString("127.0.0.%1").arg(1 + h))));
            if (!leaves.back()) QSKIP("needs the loopback addresses 127.0.0.1 to 127.0.0.20");
            QPointer<QuicConn> c = connectTo(leaves.back().get(), r.contact);
            QVERIFY(c);
            QCOMPARE(flood(leaves.back().get(), c, none.encode(), 100).value(int(Msg::KadAnswer)), 100);
        }
        KadAnswerMsg got;
        const Asked one = ask(leaves.front().get(), connectTo(leaves.front().get(), r.contact), Msg::KadRequest, none.encode());
        QVERIFY(one.type == int(Msg::KadAnswer) && got.parse(one.body));
        QVERIFY(got.responsible && got.results.isEmpty() && got.sources.isEmpty());   // contacts only
        KadRequestMsg find;
        find.kind = int(Kind::Source);
        find.target = none.target;
        find.search.emplace();
        QCOMPARE(ask(other.get(), co, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));
        const auto id = Identity::generate();
        QCOMPARE(resultsOf(ask(other.get(), co, Msg::KadRequest, keywordStore(*id, "routingword", 2, QDateTime::currentSecsSinceEpoch() + 3600))),
                 QList<quint64>(2, quint64(Stored)));
        QCOMPARE(k->answersCounted(), 2);              // the other site's two
    }

    // review of ce6f946: requests a minute per site next to those per host, 4 hosts' worth; a host past its own
    // limit adds nothing to its site's count, and another site is not touched
    void routingSiteBound()
    {
        Router r;
        Kad *k = r.n->kad();
        k->maxPerHost = 20;                            // a site 80
        KadRequestMsg none;
        none.kind = int(Kind::None);
        none.target = randomBytes(16);
        none.want = 1;
        std::vector<std::unique_ptr<Node>> leaves;
        QList<QPointer<QuicConn>> conns;
        for (const char *a : {"127.0.0.1", "127.0.0.2", "127.0.0.3", "127.0.0.4", "127.0.0.5", "127.0.1.1"}) {
            leaves.push_back(leafNode(false, QHostAddress(QString(a))));
            if (!leaves.back()) QSKIP("needs the loopback addresses 127.0.0.1 to 127.0.0.5 and 127.0.1.1");
            conns << connectTo(leaves.back().get(), r.contact);
            QVERIFY(conns.back());
        }
        const int first = flood(leaves[0].get(), conns[0], none.encode(), 100).value(int(Msg::KadAnswer));
        QVERIFY2(first <= 20, qPrintable(QString::number(first)));
        for (int h = 1; h < 4; ++h) flood(leaves[h].get(), conns[h], none.encode(), 20);
        const QMap<int, int> fifth = flood(leaves[4].get(), conns[4], none.encode(), 10);
        QCOMPARE(fifth.value(int(Msg::Error)), 10);    // the site has had its 80
        QCOMPARE(flood(leaves[5].get(), conns[5], none.encode(), 10).value(int(Msg::KadAnswer)), 10);
        // fourth fix round, 7: the 10 refused did not count for the site; 5 more let in are answered
        QCOMPARE(k->requestsPerSite(), 80);
        k->maxRequestsPerSite = 85;
        QCOMPARE(flood(leaves[4].get(), conns[4], none.encode(), 5).value(int(Msg::KadAnswer)), 5);
        // fourth fix round, 6: an index node, whose other bounds are 10 times a router's, lets a site 10 times more
        IndexNode in;
        QCOMPARE(in.n->kad()->requestsPerSite(), 10 * 4 * in.n->kad()->maxPerHost);
        QCOMPARE(Router().n->kad()->requestsPerSite(), 4 * 600);
    }

    // spec 334c62b, 5: more than 8 Error{MALFORMED} a minute on one connection close it with PROTOCOL
    void malformedCloses()
    {
        Router r;
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        int code = -2;
        connect(c, &QuicConn::closed, this, [&code](int x, bool) { code = x; });
        for (int i = 0; i < 8; ++i) QCOMPARE(ask(leaf.get(), c, Msg::KadRequest, QByteArray("\xff\xff")).type, int(Msg::Error));
        QTest::qWait(300);
        QVERIFY(c && !c->isClosed());
        ask(leaf.get(), c, Msg::KadRequest, QByteArray("\xff\xff"));
        QTRY_COMPARE_WITH_TIMEOUT(code, int(CloseProtocol), 5000);
    }

    // third audit, round 2 item (5.5): an opener whose peer sends no Hello closes the connection with PROTOCOL 30 s
    // after the handshake ended (here 3 s), not 40 s after the dial; the handshake here takes 1.5 s
    void helloWithin30sOfTheHandshake()
    {
        Node::setSecondForTests(100);
        Node::s_helloWaitMs = 3000;
        auto leaf = leafNode();
        const auto muteId = Identity::generate();
        quint16 port = 0;
        {
            QUdpSocket probe;                           // a free port, listened on only 1.5 s after the dial
            QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
            port = probe.localPort();
        }
        QElapsedTimer t;
        t.start();
        qint64 ready = -1, closed = -1;
        int code = -2;
        QPointer<QuicConn> c = leaf->dialForTests(muteId->nodeId(), Endpoint::from(QHostAddress(QHostAddress::LocalHost), port));
        QVERIFY(c);
        connect(c, &QuicConn::ready, this, [&] { ready = t.elapsed(); });
        connect(c, &QuicConn::closed, this, [&](int x, bool) { code = x; closed = t.elapsed(); });
        QTest::qWait(1500);
        QuicEndpoint mute(muteId, kNet);                // completes the handshake, never sends a Hello
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, port));
        mute.setSocket(s);
        QTRY_VERIFY_WITH_TIMEOUT(ready >= 0, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(closed >= 0, 8000);
        QCOMPARE(code, int(CloseProtocol));
        // 3 s; a coarse Qt timer may fire up to 5 % early
        QVERIFY2(closed - ready >= 2800 && closed - ready < 3800, qPrintable(QString("%1 %2").arg(ready).arg(closed)));
        Node::setSecondForTests(1000);
        Node::s_helloWaitMs = 30000;
    }

    // third audit, round 2 item (9.2, 10.2): a new local interface address is a local network signal (maintenance
    // of every bucket, Address moved armed); the first address after none is not, nor an address that went away;
    // the interfaces are listed at most every 30 s
    void localAddressChangeIsASignal()
    {
        auto n = leafNode();
        Kad *k = n->kad();
        QList<QHostAddress> addrs;
        int listed = 0;
        k->localAddresses = [&] { ++listed; return addrs; };
        k->maintainForTests();
        addrs = {QHostAddress("192.0.2.10")};            // the first one: no change
        Node::s_nowShift += 31000;
        k->maintainForTests();
        QCOMPARE(n->signalAtForTests(), qint64(0));
        addrs = {QHostAddress("192.0.2.10"), QHostAddress("2001:db8::5")};   // the first of IPv6: no change
        Node::s_nowShift += 31000;
        k->maintainForTests();
        QCOMPARE(n->signalAtForTests(), qint64(0));
        // review of 0862668, Low 2: a new IPv6 address (a privacy address, say) is no signal for the IPv4 table, and
        // link-local addresses do not count
        const QByteArray peer = randomBytes(16);
        n->markUnreachableForTests(peer);
        const int rounds = k->maintenanceRoundsForTests();
        addrs = {QHostAddress("192.0.2.10"), QHostAddress("2001:db8::5"), QHostAddress("2001:db8::6"), QHostAddress("169.254.3.4"),
                 QHostAddress("fe80::1")};
        Node::s_nowShift += 31000;
        k->maintainForTests();
        QCOMPARE(n->signalAtForTests(), qint64(0));
        QVERIFY(!n->unreachableForTests(peer));        // 9.5: a local address change in either family ends the marks
        addrs = {QHostAddress("192.0.2.10"), QHostAddress("2001:db8::5"), QHostAddress("2001:db8::6"), QHostAddress("169.254.9.9"),
                 QHostAddress("fe80::2")};
        Node::s_nowShift += 31000;
        k->maintainForTests();
        QCOMPARE(n->signalAtForTests(), qint64(0));      // only link-local ones changed
        QCOMPARE(k->maintenanceRoundsForTests(), rounds);   // no maintenance of the IPv4 table for either
        addrs = {QHostAddress("192.0.2.11"), QHostAddress("2001:db8::5")};   // a new IPv4 address
        k->maintainForTests();
        QCOMPARE(n->signalAtForTests(), qint64(0));      // not listed again within 30 s
        const int before = listed;
        Node::s_nowShift += 31000;
        k->maintainForTests();
        QCOMPARE(listed, before + 1);
        QVERIFY(n->signalAtForTests() > 0);
        QCOMPARE(k->maintenanceRoundsForTests(), rounds + 1);
        Node::s_nowShift = 0;
    }

    // third audit, round 2 item (10.2 "Maintenance"): each bucket no lookup touched for 60 min (and its random 0 to
    // 60 min) gets a lookup for a random ID in its range, one a tick; one a lookup touched is not due
    void bucketRefresh()
    {
        auto n = leafNode();
        Kad *k = n->kad();
        for (int i = 2; i < 12; ++i) k->insertForTests({randomBytes(16), Endpoint::parse(QString("127.0.0.%1:4999").arg(i))});
        QVERIFY(k->contacts() >= 2);
        const QByteArray own = k->ownRoutingForTests();
        const auto common = [](const QByteArray &a, const QByteArray &b) {
            for (int i = 0; i < 16; ++i)
                if (const quint8 x = quint8(a[i] ^ b[i])) return i * 8 + int(qCountLeadingZeroBits(x));
            return 128;
        };
        QSet<int> buckets;
        for (const Contact &c : k->tableForTests()) buckets.insert(common(own, routingId(c.id, c.ep, n->named())));
        for (int i = 0; i < 5; ++i) {                   // the 4 first lookups (9.2), 5 s apart; buckets seen first
            k->maintainForTests();
            Node::s_nowShift += 5000;
        }
        const int before = k->bucketRefreshes();
        Node::s_nowShift += 59 * 60000;
        k->maintainForTests();
        QCOMPARE(k->bucketRefreshes(), before);         // under 60 min
        Node::s_nowShift += 200 * 60000;                // past 60 min and the most spread since any lookup
        for (int i = 0; i < int(buckets.size()) + 3; ++i) k->maintainForTests();
        QCOMPARE(k->bucketRefreshes(), before + int(buckets.size()));   // each once, one a tick
        Node::s_nowShift = 0;
    }

    // [ed3k-avail] the ed3k authors' finding 5 on 6.02 (9.2, 10.2): the addresses of a virtual interface (a VPN's
    // tunnel) count for the local signal; those of an interface down, not running or loopback do not
    void virtualInterfacesCount()
    {
        using NI = QNetworkInterface;
        const NI::InterfaceFlags live = NI::IsUp | NI::IsRunning;
        QVERIFY(Kad::countsAsLocal(live, NI::Virtual));
        QVERIFY(Kad::countsAsLocal(live, NI::Ethernet));
        QVERIFY(Kad::countsAsLocal(live, NI::Wifi));
        QVERIFY(!Kad::countsAsLocal(NI::IsUp, NI::Virtual));
        QVERIFY(!Kad::countsAsLocal(NI::IsRunning, NI::Ethernet));
        QVERIFY(!Kad::countsAsLocal(live | NI::IsLoopBack, NI::Loopback));
        QVERIFY(!Kad::countsAsLocal(live, NI::Loopback));
    }

    // [ed3k-avail] the ed3k authors' finding 6 on 6.02 (10.2 "Maintenance"): a bucket whose contacts all went is still
    // a bucket of the table: it gets its lookup when no lookup touched it for 60 min (6.02 forgot it)
    void emptiedBucketRefreshed()
    {
        auto n = leafNode();
        Kad *k = n->kad();
        for (int i = 2; i < 12; ++i) k->insertForTests({randomBytes(16), Endpoint::parse(QString("127.0.0.%1:4999").arg(i))});
        const QByteArray own = k->ownRoutingForTests();
        const auto common = [](const QByteArray &a, const QByteArray &b) {
            for (int i = 0; i < 16; ++i)
                if (const quint8 x = quint8(a[i] ^ b[i])) return i * 8 + int(qCountLeadingZeroBits(x));
            return 128;
        };
        QHash<int, QList<QByteArray>> byBucket;
        for (const Contact &c : k->tableForTests()) byBucket[common(own, routingId(c.id, c.ep, n->named()))] << c.id;
        QVERIFY(byBucket.size() >= 2);
        for (int i = 0; i < 5; ++i) {                   // the first lookups; buckets seen first
            k->maintainForTests();
            Node::s_nowShift += 5000;
        }
        const int emptied = byBucket.keys().first();
        for (const QByteArray &id : byBucket.value(emptied)) k->removeForTests(id);
        k->maintainForTests();
        const int before = k->bucketRefreshes();
        Node::s_nowShift += 200 * 60000;
        for (int i = 0; i < int(byBucket.size()) + 3; ++i) k->maintainForTests();
        QCOMPARE(k->bucketRefreshes(), before + int(byBucket.size()));   // the emptied one too
        Node::s_nowShift = 0;
    }

    // 4.6 (spec 334c62b): an opener holding two connections to one peer (a dial race) closes the later one with
    // CLOSED at once; the first stays
    void dialRaceClosesTheLater()
    {
        Router r;
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        int code = -2;
        QPointer<QuicConn> second = leaf->dialForTests(r.contact.id, r.contact.ep);
        connect(second, &QuicConn::closed, this, [&code](int x, bool) { code = x; });
        QTRY_COMPARE_WITH_TIMEOUT(code, int(CloseNormal), 3000);
        QVERIFY(c && c->isReady());
        QCOMPARE(leaf->connectionTo(r.contact.id), c.data());
    }

    // third fix round, L1 (10.3, 10.8): a sender over its share (host or site) gets BUSY for every record of a
    // Store, in a responsible answer with its contacts, and Error{BUSY} for a search; the node as a whole out of
    // room answers Error{BUSY}
    void senderLimitsBusyPerRecord()
    {
        Router r;
        auto a = leafNode(), d = leafNode(false, QHostAddress("127.0.1.1"));
        if (!d) QSKIP("needs the loopback address 127.0.1.1");
        QPointer<QuicConn> ca = connectTo(a.get(), r.contact), cd = connectTo(d.get(), r.contact);
        QVERIFY(ca && cd);
        Kad *k = r.n->kad();
        k->maxAnswers = 80;                            // a host 10 a minute
        // a contact of the table at the target itself: closer than this node, so in every answer's contacts
        const Contact atTarget{randomBytes(16), Endpoint::parse("127.0.5.5:4680")};
        k->insertForTests(atTarget);
        const QByteArray target = routingId(atTarget.id, atTarget.ep, r.n->named());
        KadRequestMsg find;
        find.kind = int(Kind::Keyword);
        find.target = target;
        find.want = 1;
        find.search.emplace();
        for (int i = 0; i < 10; ++i) QCOMPARE(ask(a.get(), ca, Msg::KadRequest, find.encode()).type, int(Msg::KadAnswer));
        QCOMPARE(ask(a.get(), ca, Msg::KadRequest, find.encode()).type, int(Msg::Error));   // a search: Error{BUSY}
        KadRequestMsg st;                              // 3 records (never looked at: the sender is over its share)
        QVERIFY(st.parse(keywordStore(*Identity::generate(), "shareword", 3, QDateTime::currentSecsSinceEpoch() + 3600)));
        st.target = target;
        st.want = 1;
        const Asked over = ask(a.get(), ca, Msg::KadRequest, st.encode());
        KadAnswerMsg got;
        QCOMPARE(over.type, int(Msg::KadAnswer));
        QVERIFY(got.parse(over.body));
        QCOMPARE(got.results, QList<quint64>(3, quint64(BusyResult)));
        QVERIFY(got.responsible);
        QList<Contact> contacts;
        QVERIFY(parseContacts(got.nodes4, false, &contacts));
        QCOMPARE(contacts.size(), qsizetype(1));
        QCOMPARE(contacts[0].id, atTarget.id);
        // the node as a whole: no room for another answer, Error{BUSY} also for another site's Store
        k->maxAnswers = k->answersCounted();
        QCOMPARE(ask(d.get(), cd, Msg::KadRequest, st.encode()).type, int(Msg::Error));
    }

    // third fix round, L4: a site's share is never less than two hosts', also at the floor of the answer bytes
    void siteFloorTwoHosts()
    {
        Router r;
        Kad *k = r.n->kad();
        k->upLimit = [] { return 1; };                 // a very low upload limit: the budget at its floor, 256 KiB
        QCOMPARE(k->answerBytesPerMinute(), qint64(256 * 1024));
        QCOMPARE(k->answerBytesPerHost(), qint64(64 * 1024));
        QCOMPARE(k->answerBytesPerSite(), 2 * k->answerBytesPerHost());
        k->maxAnswers = 16;
        QCOMPARE(k->answersPerSite(), 2 * k->answersPerHost());
        k->maxRecordsInAll = 100;
        QCOMPARE(k->recordsPerSite(), 2 * k->maxRecordsPerHost);
        k->maxVerifies = 100;
        QCOMPARE(k->verifiesPerSite(), 2 * k->verifiesPerHost());
    }

    // second fix round, N4: of the records offered a minute by all hosts a site has a quarter (never less than
    // one host's bound), so many hosts of one site do not fill it for the others
    void siteShareOfRecords()
    {
        Router r;
        auto a = leafNode(), b = leafNode(false, QHostAddress("127.0.0.2")), c = leafNode(false, QHostAddress("127.0.0.3")),
             d = leafNode(false, QHostAddress("127.0.1.1"));
        if (!b || !c || !d) QSKIP("needs the loopback addresses 127.0.0.2, 127.0.0.3 and 127.0.1.1");
        QPointer<QuicConn> ca = connectTo(a.get(), r.contact), cb = connectTo(b.get(), r.contact), cc = connectTo(c.get(), r.contact),
                           cd = connectTo(d.get(), r.contact);
        QVERIFY(ca && cb && cc && cd);
        Kad *k = r.n->kad();
        k->maxRecordsInAll = 4800;                     // a site 1,200 a minute, two hosts' bound
        k->maxVerifies = 30000;                        // every record's signature checked
        QCOMPARE(k->recordsPerSite(), 1200);
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        QHash<Node *, std::shared_ptr<Identity>> ids;                 // a publisher each (1,000 files a key and word)
        const auto store = [&](Node *n, QuicConn *x, int records) {
            if (!ids.contains(n)) ids.insert(n, Identity::generate());
            return resultsOf(ask(n, x, Msg::KadRequest, keywordStore(*ids.value(n), "siteword", records, t + 3600)));
        };
        for (const auto &[n, x] : {std::pair{a.get(), ca.data()}, std::pair{b.get(), cb.data()}}) {
            QCOMPARE(store(n, x, 300), QList<quint64>(256, quint64(Stored)) + QList<quint64>(44, quint64(Rejected)));
            QCOMPARE(store(n, x, 256), QList<quint64>(256, quint64(Stored)));
            QCOMPARE(store(n, x, 256), QList<quint64>(256, quint64(BusyResult)));   // past its own 600
        }
        // the site has had its 1,200: a third host of it gets BUSY, a host of another site is taken
        QCOMPARE(store(c.get(), cc, 10), QList<quint64>(10, quint64(BusyResult)));
        QCOMPARE(store(d.get(), cd, 10), QList<quint64>(10, quint64(Stored)));
    }

    // second fix round, N2: whether the answer fits is asked before the work, so a Store that was applied is
    // always answered with its results, never Error{BUSY}; the next one is refused before any work
    void appliedStoreAnswered()
    {
        Router r;
        auto leaf = leafNode();
        QPointer<QuicConn> c = connectTo(leaf.get(), r.contact);
        QVERIFY(c);
        Kad *k = r.n->kad();
        k->maxAnswerBytesPerHost = 2;                  // less than the answer of the first Store
        const qint64 t = QDateTime::currentSecsSinceEpoch();
        const auto id = Identity::generate();
        QCOMPARE(resultsOf(ask(leaf.get(), c, Msg::KadRequest, keywordStore(*id, "appliedword", 3, t + 3600))),
                 QList<quint64>(3, quint64(Stored)));
        QVERIFY(k->answeredBytesTo(Endpoint::from(QHostAddress::LocalHost, 1)) > 2);
        QCOMPARE(ask(leaf.get(), c, Msg::KadRequest, keywordStore(*id, "appliedword", 3, t + 3600)).type, int(Msg::Error));
        KadRequestMsg find;
        find.kind = int(Kind::Keyword);
        find.target = keywordTarget("appliedword");
        find.search.emplace();
        KadAnswerMsg got;
        k->maxAnswerBytesPerHost = -1;
        const Asked a = ask(leaf.get(), c, Msg::KadRequest, find.encode());
        QVERIFY(a.type == int(Msg::KadAnswer) && got.parse(a.body));
        QCOMPARE(got.files.size(), qsizetype(3));                 // the first three only
    }

    // second audit, 10 and head drift: the routing table. ROUTER only with an adopted endpoint; a contact's port
    // is Hello's; a Hello verifies no contact (only a KadAnswer); a new own routing ID places the table again,
    // oldest first, and removes what no longer fits
    void routingTable()
    {
        Router r;
        QVERIFY(r.n->actsAsRouter());
        r.n->adoptForTests(Endpoint());
        r.n->unaskedForTests("site one");              // open (9.2), but no endpoint adopted
        r.n->unaskedForTests("site two");
        QCOMPARE(r.n->nat(), Node::NatOpen);
        QVERIFY(!r.n->actsAsRouter());
        auto leaf = leafNode();
        QPointer<QuicConn> c0 = connectTo(leaf.get(), r.contact);
        QVERIFY(c0 && leaf->session(c0));
        QVERIFY(!(leaf->session(c0)->hello.caps & CapRouter));
        r.n->adoptForTests(r.contact.ep);
        // Hello's port, the observed address
        Router b;
        QPointer<QuicConn> c = connectTo(leaf.get(), b.contact);
        QVERIFY(c);
        Kad *k = leaf->kad();
        k->setPassiveForTests();
        HelloMsg h;
        h.caps = CapRouter;
        h.nat = 1;
        Endpoint claimed = c->remote();
        claimed.port = quint16(claimed.port == 4000 ? 4001 : 4000);
        h.ep4 = claimed.wire();
        const auto has = [&](const Endpoint &e) {
            for (const Contact &x : k->tableForTests())
                if (x.id == b.n->id()) return x.ep == e;
            return false;
        };
        k->onSession(c, h);
        QVERIFY(has(claimed));
        // one that dialled us: Hello's port only when it is the one observed; another one waits until we dial it
        Kad *bk = b.n->kad();
        bk->setPassiveForTests();
        QuicConn *incoming = b.n->connectionTo(leaf->id());
        QVERIFY(incoming && !incoming->weDialled());
        const auto heldAt = [&] {
            for (const Contact &x : bk->tableForTests())
                if (x.id == leaf->id()) return x.ep;
            return Endpoint();
        };
        // spec 334c62b: one that dialled us goes in only after our own connection to its observed endpoint saw
        // ROUTER and nat = 1. This leaf claims both in a Hello on its own connection; ours finds a leaf
        HelloMsg hi = h;
        hi.ep4 = incoming->remote().wire();
        bk->onSession(incoming, hi);
        QTest::qWait(2000);
        QVERIFY(!heldAt().isValid());
        // a router that dials us is verified so, at its observed endpoint, with the dialled-in mark
        Router d;
        QPointer<QuicConn> db = connectTo(d.n.get(), b.contact);
        QVERIFY(db);
        QTRY_VERIFY_WITH_TIMEOUT(bk->dialledInForTests(d.n->id()), 10000);
        QuicConn *from = b.n->connectionTo(d.n->id());
        QVERIFY(from);
        // a Hello again: verified stays when it was (only a KadAnswer verifies)
        k->ageForTests(61 * 60000);
        const qint64 aged = k->verifiedForTests(b.n->id());
        k->onSession(c, h);
        QCOMPARE(k->verifiedForTests(b.n->id()), aged);
        k->worked(b.n->id());
        QVERIFY(k->verifiedForTests(b.n->id()) > aged);
        // no ep4: nothing advertised in IPv4, no contact
        h.ep4.clear();
        k->onSession(c, h);
        QCOMPARE(k->verifiedForTests(b.n->id()), qint64(-1));
        // re-bucketing: two public endpoints whose routing IDs differ in the first bit
        Router m;
        Kad *mk = m.n->kad();
        mk->setPassiveForTests();
        const QByteArray id = m.n->id();
        Endpoint ea = Endpoint::parse("198.18.1.1:4680"), eb;
        const QByteArray ra = routingId(id, ea, true);
        for (int i = 2; i < 250 && !eb.isValid(); ++i) {
            const Endpoint e = Endpoint::parse(QString("198.18.%1.1:4680").arg(i));
            if ((quint8(routingId(id, e, true)[0]) ^ quint8(ra[0])) & 0x80) eb = e;
        }
        QVERIFY(eb.isValid());
        m.n->adoptForTests(ea);
        QCOMPARE(mk->ownRoutingForTests(), ra);
        // 12 contacts in 12 buckets under ra (sharing 1 to 12 leading bits with it), all in bucket 0 under rb
        QList<Contact> in;
        for (int i = 0; i < 12; ++i) {
            QByteArray cid = ra;
            cid[(i + 1) / 8] = char(quint8(cid[(i + 1) / 8]) ^ (0x80 >> ((i + 1) % 8)));
            in << Contact{cid, Endpoint::parse(QString("127.0.0.1:%1").arg(5000 + i))};   // routing ID = node ID here
            mk->insertForTests(in.last());
        }
        QCOMPARE(mk->contacts(), 12);
        const int asked = mk->refreshes();
        m.n->adoptForTests(eb);
        const QList<Contact> now = mk->tableForTests();
        QCOMPARE(now.size(), 10);                      // K = 10 a bucket: the 2 newest went
        for (int i = 0; i < 10; ++i) QCOMPARE(now[i].id, in[i].id);
        // trimmed only by re-bucketing: their host is not held back an hour (ip-diversity 2.1, spec 334c62b)
        {
            QByteArray cid = mk->ownRoutingForTests();
            cid[0] = char(quint8(cid[0]) ^ 0x40);      // bucket 1 under the new routing ID, which has room
            mk->insertForTests(Contact{cid, Endpoint::parse("127.0.0.1:5200")});
            QCOMPARE(mk->contacts(), 11);
            mk->removeForTests(cid);
        }
        mk->maintainForTests();                        // and every contact is looked at soon
        QVERIFY(mk->refreshes() > asked || mk->verifiedForTests(in[0].id) < Node::now() - 55 * 60000);
        // the endpoint lost: the table keeps its order (the last adopted endpoint's routing ID)
        const QByteArray rb = mk->ownRoutingForTests();
        m.n->adoptForTests(Endpoint());
        QCOMPARE(mk->ownRoutingForTests(), rb);
        QCOMPARE(mk->tableForTests().size(), 10);
    }

    // spec 334c62b, 10.2: a contact verified is asked again 60 min later plus a random 0 to 60 min, so a quiet
    // node does not ask them all at once; only on a connection it dialled
    void refreshSpread()
    {
        Router r;
        Kad *k = r.n->kad();
        k->setPassiveForTests();
        QSet<qint64> due, inserted;
        for (int i = 0; i < 20; ++i) {
            const Contact c{randomBytes(16), Endpoint::parse(QString("127.0.0.1:%1").arg(6000 + i))};
            k->insertForTests(c);
            qint64 in = k->dueInForTests(c.id);        // spread from the insert on
            if (in == -1) continue;                    // its bucket was full
            QVERIFY2(in > 59 * 60000 && in <= 120 * 60000, qPrintable(QString::number(in)));
            inserted.insert(in / 60000);
            k->worked(c.id);                           // and drawn again when it answers
            in = k->dueInForTests(c.id);
            QVERIFY2(in > 59 * 60000 && in <= 120 * 60000, qPrintable(QString::number(in)));
            due.insert(in / 60000);
        }
        QVERIFY(inserted.size() > 3);
        QVERIFY(due.size() > 3);
    }

    // spec 334c62b, 10.4: a node that answers not responsible for a kind takes no place in the closest set, nor
    // does a leaf; the store is judged over the routers that are
    void closestSetOfRouters()
    {
        Router a, b;
        auto leaf = leafNode();
        Kad *k = leaf->kad();
        k->insertForTests(a.contact);
        k->insertForTests(b.contact);
        b.n->setClosedForTests(true);                  // b no longer a router: not responsible, no ROUTER
        KadRequestMsg op;
        op.kind = int(Kind::Source);
        op.target = randomBytes(16);
        op.store.emplace();
        op.store->source = PeerRec();
        bool over = false;
        Kad::Result got;
        k->lookup(op, {}, [&](const Kad::Result &r) { got = r; over = true; });
        QTRY_VERIFY_WITH_TIMEOUT(over, 20000);
        QCOMPARE(got.closest.size(), 1);
        QCOMPARE(got.closest[0].id, a.contact.id);
    }

    // second audit, 10: bootstrap.md 4.1, a store walks no table of fewer than 10 contacts (it asks the index
    // node alone); the source batch goes to the one index node logged in to, not to every one connected; the
    // levels of keyword-load.md 3 belong to one index node
    void storeHoldAndOneIndexNode()
    {
        Node::Options o;
        o.network = kNet;                              // storeNeedsContacts stays 10
        Node n(Identity::generate(), o);
        n.kad()->setPassiveForTests();
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        Router r;
        IndexNode ix;
        QVERIFY(connectTo(&n, r.contact));
        QVERIFY(connectTo(&n, ix.contact));
        QTRY_COMPARE_WITH_TIMEOUT(n.kad()->contacts(), 1, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(n.kad()->indexNodes().size(), 1, 10000);
        QVERIFY(n.kad()->canStore());
        const int atRouter = r.n->kad()->requestsAnswered(), atIndex = ix.n->kad()->requestsAnswered();
        KadRequestMsg op;
        op.kind = int(Kind::Source);
        op.target = randomBytes(16);
        op.store.emplace();
        op.store->source = PeerRec();
        bool done = false;
        n.kad()->lookup(op, {}, [&](const Kad::Result &) { done = true; });
        QTRY_VERIFY_WITH_TIMEOUT(done, 20000);
        QCOMPARE(ix.n->kad()->requestsAnswered(), atIndex + 1);
        QCOMPARE(r.n->kad()->requestsAnswered(), atRouter);   // the table of 1 is not walked for a store
        KadRequestMsg find = op;                       // a search is not held
        find.store.reset();
        find.search.emplace();
        done = false;
        n.kad()->lookup(find, {}, [&](const Kad::Result &) { done = true; });
        QTRY_VERIFY_WITH_TIMEOUT(done, 20000);
        QVERIFY(r.n->kad()->requestsAnswered() > atRouter);
        // the batch: two index nodes connected, two files; each source at one index node only
        IndexNode i1, i2;
        User a;
        a.p->setSharedFiles({a.lib.add("Batch.one.sample.mkv", randomBytes(300000)), a.lib.add("Batch.two.sample.mkv", randomBytes(300000))});
        a.p->start();
        a.p->addServer(nodeLink(i1.contact), {});
        a.p->addServer(nodeLink(i2.contact), {});
        QTRY_COMPARE_WITH_TIMEOUT(a.p->node()->kad()->indexNodes().size(), 2, 20000);
        const auto held = [&] { return i1.n->kad()->records()->sources() + i2.n->kad()->records()->sources(); };
        QTRY_COMPARE_WITH_TIMEOUT(held(), 2, 30000);
        QTest::qWait(1500);
        QCOMPARE(held(), 2);
        QCOMPARE(qMin(i1.n->kad()->records()->sources(), i2.n->kad()->records()->sources()), 0);
        // levels: another index node, every file at level 0 again
        Publisher *pub = a.p->publisher();
        const QByteArray root = randomBytes(32);
        pub->useIndexNode("node one");
        pub->setLevelForTests("levelword", root, 3);
        pub->useIndexNode("node one");
        QCOMPARE(pub->levelOf("levelword", root), 3);
        pub->useIndexNode("node two");
        QCOMPARE(pub->levelOf("levelword", root), 0);
    }
};

QTEST_GUILESS_MAIN(TstEd3kRouter)
#include "tst_ed3k_router.moc"

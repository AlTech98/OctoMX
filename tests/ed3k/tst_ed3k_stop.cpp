// SPDX-License-Identifier: GPL-3.0-or-later
// [hot-603] ed3k stopped while it works: at the program's close, when ed3k is switched off and when a setting restarts
// it. Issue 54: 6.02 crashed at close while a store of the shared files was on its way (the lookup of the store ended
// when the node closed its connections and called back into the publisher the plugin had deleted one line earlier).
// The rule tested here: from Node::shutdown() on, no lookup and no request of the node calls back; a dial's waiter is
// told "not reached", and each of them checks its own life. Everything runs on this computer, in a named test
// network, with generated data. Built with MALLOC_PERTURB_ (ctest), so memory used after it was freed holds garbage
// and a use after free does not pass by chance; an address sanitizer build shows it at once.
#include "ed3k_test_util.h"
#include "ed3k_words.h"

namespace {

// a contact that never answers: a port that is bound and never read
struct Silent {
    QUdpSocket s;
    Contact c;
    Silent()
    {
        if (!s.bind(QHostAddress::LocalHost, 0)) qFatal("no port");
        c = {randomBytes(16), Endpoint::from(QHostAddress::LocalHost, s.localPort())};
    }
};

std::unique_ptr<Node> startedNode()
{
    Node::Options o;
    o.network = kNet;
    o.storeNeedsContacts = 1;
    auto n = std::make_unique<Node>(Identity::generate(), o);
    auto *s = new QUdpSocket;
    if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
    n->start(s);
    return n;
}

KadRequestMsg sourceStore(const QByteArray &root)
{
    KadRequestMsg op;
    op.kind = int(Kind::Source);
    op.target = fileTarget(root);
    op.store.emplace();
    op.store->source = PeerRec();
    return op;
}

// what the index node is asked: a keyword store, or a store that names other files (`also`)
bool keywordStore(int type, const QByteArray &body)
{
    KadRequestMsg m;
    return type == int(Msg::KadRequest) && m.parse(body) && m.store && m.kind == int(Kind::Keyword);
}

bool storeWithAlso(int type, const QByteArray &body)
{
    KadRequestMsg m;
    return type == int(Msg::KadRequest) && m.parse(body) && m.store && !m.store->also.isEmpty();
}

struct Spread {                                                // Publisher::s_startSpread for one test
    qint64 was = Publisher::s_startSpread, wasEach = Publisher::s_spreadEach;
    // [small-611] the whole window for one file too (a file spreads over 20 s otherwise)
    explicit Spread(qint64 ms) { Publisher::s_startSpread = Publisher::s_spreadEach = ms; }
    ~Spread() { Publisher::s_startSpread = was; Publisher::s_spreadEach = wasEach; }
};

} // namespace

class TstEd3kStop : public QObject {
    Q_OBJECT
private:
    // a user sharing `files` files whose trees are known (no first-start reading), started
    static void share(User &u, int files, QList<SharedFile> *out = nullptr)
    {
        QList<SharedFile> l;
        for (int i = 0; i < files; ++i) {
            const SharedFile f = u.lib.add(QStringLiteral("Big Buck Bunny part %1.mkv").arg(i + 1), randomBytes(int(2 * kBlock + 100 + i)));
            knownTree(u.dir.filePath("ed3k"), u.lib, f);
            l << f;
        }
        u.p->start();
        QVERIFY(u.p->node());
        u.p->setSharedFiles(l);
        QTRY_COMPARE(int(u.p->share()->files().size()), files);
        if (out) *out = l;
    }

    // stopped, deleted or restarted the way the program does it; nothing may call into what went
    static void end(User &u, const QString &how)
    {
        if (how == "stop") {                                   // switched off, or the program closes (stopAll)
            u.p->stop();
            QVERIFY(!u.p->publisher() && !u.p->node());
        } else if (how == "delete") {                          // the plugin goes (~Ed3kPlugin stops it first)
            u.p.reset();
        } else {                                               // a setting that restarts it (port, router, a proxy)
            u.p->stop();
            u.p->start();
            QVERIFY(u.p->publisher() && u.p->node());
        }
        QTest::qWait(300);                                     // whatever was scheduled runs now, or never
        if (u.p) u.p->stop();
    }

private slots:
    // Kad: a lookup still asking when its node shuts down ends without calling back, and none starts after
    void lookupsEndWithTheNode()
    {
        auto n = startedNode();
        Silent quiet;
        n->kad()->insertForTests(quiet.c);
        QCOMPARE(n->kad()->tableForTests().size(), 1);
        int each = 0, done = 0;
        n->kad()->lookup(sourceStore(randomBytes(32)), [&](const KadAnswerMsg &, QuicConn *) { ++each; },
                         [&](const Kad::Result &) { ++done; });
        QTRY_VERIFY(n->handshakesForTests() > 0);             // the store asks the silent contact
        QCOMPARE(done, 0);
        n->shutdown();
        QCOMPARE(done, 0);
        QCOMPARE(each, 0);
        n->kad()->lookup(sourceStore(randomBytes(32)), [&](const KadAnswerMsg &, QuicConn *) { ++each; },
                         [&](const Kad::Result &) { ++done; });
        QTest::qWait(300);
        QCOMPARE(done, 0);
        QCOMPARE(each, 0);
        QTRY_COMPARE(n->kad()->findChildren<Lookup *>().size(), 0);   // ended, not left waiting
    }

    // Node: a request still unanswered when its node shuts down is not answered by the end either
    void requestsEndWithTheNode()
    {
        auto a = startedNode(), b = startedNode();
        b->holdForTests = [](int type, const QByteArray &) { return type == int(Msg::KadRequest); };
        QPointer<QuicConn> conn;
        PeerAddr p;
        p.id = b->id();
        p.ep = b->adopted();
        a->reach(p, [&](QuicConn *c) { conn = c; });
        QTRY_VERIFY(conn);
        int answered = 0;
        KadRequestMsg op;
        op.target = randomBytes(16);
        a->request(conn, Msg::KadRequest, op.encode(), 10000, [&](int, const QByteArray &) { ++answered; });
        QTRY_COMPARE(b->heldForTests(), 1);
        a->shutdown();
        QTest::qWait(300);
        QCOMPARE(answered, 0);
        a->request(conn, Msg::KadRequest, op.encode(), 10000, [&](int, const QByteArray &) { ++answered; });
        QTest::qWait(300);
        QCOMPARE(answered, 0);
        // a dial's waiter is still told "not reached" (an engine source must learn it), from the node's own loop
        int notReached = 0;
        PeerAddr gone;
        gone.id = randomBytes(16);
        gone.ep = Endpoint::from(QHostAddress::LocalHost, 9);
        a->reach(gone, [&](QuicConn *c) { notReached += !c; });
        QTRY_COMPARE(notReached, 1);
    }

    // issue 54: the plugin stopped, deleted or restarted while its publisher stores a source or a keyword record,
    // the lookup waiting for a contact that does not answer
    void stopWhileStoring_data()
    {
        QTest::addColumn<QString>("what");
        QTest::addColumn<QString>("how");
        for (const char *what : {"source", "keyword"})
            for (const char *how : {"stop", "delete", "restart"}) QTest::newRow(QByteArray(what) + " " + how) << what << how;
    }
    void stopWhileStoring()
    {
        QFETCH(QString, what);
        QFETCH(QString, how);
        // a keyword first: the source records of a start are spread over the hour (10.4), the keywords are not
        Spread spread(what == "keyword" ? 3600 * 1000 : 0);
        User u;
        QList<SharedFile> files;
        share(u, 1, &files);
        if (QTest::currentTestFailed()) return;
        Silent quiet;
        u.p->node()->kad()->insertForTests(quiet.c);
        QTRY_VERIFY_WITH_TIMEOUT(u.p->publisher()->busyForTests() && u.p->node()->handshakesForTests() > 0, 10000);
        const QByteArray root = u.p->share()->files().cbegin()->root;
        if (what == "keyword") QVERIFY(u.p->publisher()->sourceDueIn(root) > 0);    // not the source: not due
        else QVERIFY(u.p->publisher()->sourceDueIn(root) <= 0);                      // asked now
        end(u, how);
    }

    // the step at the index node (11): a keyword store left unanswered there
    void stopWhileIndexStep_data()
    {
        QTest::addColumn<QString>("how");
        for (const char *how : {"stop", "delete", "restart"}) QTest::newRow(how) << how;
    }
    void stopWhileIndexStep()
    {
        QFETCH(QString, how);
        Spread spread(3600 * 1000);
        IndexNode index;
        index.n->holdForTests = keywordStore;
        User u;
        share(u, 1);
        if (QTest::currentTestFailed()) return;
        u.p->addServer(nodeLink(index.contact), {});
        QTRY_VERIFY_WITH_TIMEOUT(index.n->heldForTests() > 0, 10000);
        QVERIFY(u.p->publisher()->busyForTests());
        end(u, how);
    }

    // the 10 s requests for the files close to a stored one (`also`), left unanswered
    void stopWhileAlsoRequests_data()
    {
        QTest::addColumn<QString>("how");
        for (const char *how : {"stop", "delete", "restart"}) QTest::newRow(how) << how;
    }
    void stopWhileAlsoRequests()
    {
        QFETCH(QString, how);
        Spread spread(0);
        IndexNode index;
        index.n->holdForTests = storeWithAlso;
        User u;
        share(u, 3);
        if (QTest::currentTestFailed()) return;
        u.p->addServer(nodeLink(index.contact), {});
        QTRY_VERIFY_WITH_TIMEOUT(index.n->heldForTests() > 0, 10000);
        end(u, how);
    }

    // the plugin's own lookups: a search and a download's sources still asking
    void stopWhileSearching_data()
    {
        QTest::addColumn<QString>("how");
        for (const char *how : {"stop", "delete", "restart"}) QTest::newRow(how) << how;
    }
    void stopWhileSearching()
    {
        QFETCH(QString, how);
        Spread spread(3600 * 1000);
        User u;
        u.p->start();
        Silent quiet;
        u.p->node()->kad()->insertForTests(quiet.c);
        int done = 0;
        connect(u.p.get(), &NetworkPlugin::searchDone, this, [&] { ++done; });
        SearchQuery q;
        q.id = 7;
        q.text = "bunny";
        q.maxResults = 100;
        u.p->search(q);
        FileHashes h;
        h.blake3 = randomBytes(32);
        u.p->findSources("download 1", h, 1000000, "bunny.mkv");
        QTRY_VERIFY(u.p->node()->handshakesForTests() > 0);
        end(u, how);
        if (how != "delete") QCOMPARE(done, 1);                // a search stopped is reported done once
    }
};

QTEST_GUILESS_MAIN(TstEd3kStop)
#include "tst_ed3k_stop.moc"

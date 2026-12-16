// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k end to end on this computer: an index node, a user who shares and one who downloads, in a named
// test network that cannot reach the public one. Only generated data.
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_test_util.h"
#include "mxhash/blake3.h"
#include "mxhash/links.h"

class TstEd3kNetwork : public QObject {
    Q_OBJECT
    static SearchSource sourceOf(const User &u)
    {
        PeerAddr a;
        a.id = u.p->node()->id();
        a.ep = u.p->node()->adopted();
        SearchSource s;
        s.net = Net::Ed3k;
        s.uri = peerUri(a);
        return s;
    }
private slots:
    void cleanup()
    {
        Node::setSecondForTests(1000);
        SourceHub::s_clockShift = 0;
        Publisher::s_startSpread = 0;
    }
    void publishSearchDownload()
    {
        IndexNode index;
        User a, b;
        const QByteArray content = randomBytes(5 * int(kBlock) + 12345);
        const SharedFile big = a.lib.add("Big.Buck.Bunny.test.mkv", content);
        const SharedFile note = a.lib.add("Big Buck Bunny notes.txt", "a small file");
        a.p->setSharedFiles({big, note});
        a.p->start();
        b.p->start();
        a.p->addServer(nodeLink(index.contact), {});
        b.p->addServer(nodeLink(index.contact), {});
        QTRY_COMPARE_WITH_TIMEOUT(index.n->kad()->records()->files(), 2, 30000);
        QTRY_COMPARE_WITH_TIMEOUT(index.n->kad()->records()->sources(), 2, 30000);
        const auto under = [&](const char *word) {         // keywords go out one by one
            KadAnswerMsg x;
            index.n->kad()->records()->findFiles(keywordTarget(word), {}, &x, QDateTime::currentSecsSinceEpoch());
            return int(x.files.size());
        };
        QTRY_COMPARE_WITH_TIMEOUT(under("bunny"), 2, 30000);
        QTRY_COMPARE_WITH_TIMEOUT(b.p->status().state, ConnState::Connected, 10000);

        QSignalSpy hits(b.p.get(), &NetworkPlugin::searchHits), done(b.p.get(), &NetworkPlugin::searchDone);
        SearchQuery q;
        q.id = 7;
        q.text = "bunny BIG buck";
        q.type = MediaType::Video;
        b.p->search(q);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 10000);
        QCOMPARE(hits.size(), 1);
        const auto l = hits[0][1].value<QList<SearchHit>>();
        QCOMPARE(l.size(), 1);                             // the text file is not a video
        const SearchHit h = l[0];
        QCOMPARE(h.fileName, big.name);
        QCOMPARE(h.size, big.size);
        QCOMPARE(h.hashes.blake3, mx::hash::Blake3::hash(content));
        QVERIFY(h.hashes.ed2k.isEmpty());                  // only a claim

        QSignalSpy found(b.p.get(), &NetworkPlugin::sourcesFound), more(b.p.get(), &NetworkPlugin::hashesLearned);
        b.p->findSources("d1", h.hashes, h.size, h.fileName);
        QTRY_COMPARE_WITH_TIMEOUT(found.size(), 1, 10000);
        const auto src = found[0][1].value<QList<SearchSource>>();
        QCOMPARE(src.size(), 1);
        QSignalSpy ups(a.p.get(), &NetworkPlugin::uploadChanged);
        Fetch f(b.p->openSource("d1", h.hashes, h.size, src[0]), h.size, 100000);      // requests that fit no block
        QTRY_VERIFY2_WITH_TIMEOUT(f.done == h.size || !f.error.isEmpty(), qPrintable(f.s->stateText()), 20000);
        QCOMPARE(f.error, QString());
        QVERIFY(f.got == content);
        QCOMPARE(more.size(), 1);
        QCOMPARE(more[0][1].value<FileHashes>().ed2k, big.hashes.ed2k);
        QVERIFY(!ups.isEmpty());
        // a file of one block needs no hash exchange
        FileHashes small;
        small.blake3 = mx::hash::Blake3::hash("a small file");
        QVERIFY(!b.p->openSource("d2", FileHashes(), 12, src[0]));
        std::unique_ptr<RangeSource> none(b.p->openSource("d2", small, 12, sourceOf(a)));
        none.reset();
        Fetch g(b.p->openSource("d2", small, 12, sourceOf(a)), 12, 256 * 1024);
        QTRY_VERIFY_WITH_TIMEOUT(g.done == 12 || !g.error.isEmpty(), 10000);
        QCOMPARE(g.got, QByteArray("a small file"));
        // the network is switched off while the engine still holds a source
        b.p->stop();
        QTRY_VERIFY_WITH_TIMEOUT(g.s->state() == RangeSource::Failed || g.s->state() == RangeSource::Closed, 5000);
        g.s->open();
        QTest::qWait(20);
        QCOMPARE(g.s->state(), RangeSource::Failed);
    }
    // second audit, 8: the hash values and size proof of a file outlive its sources (a pause, every source gone)
    void valuesOutliveSources()
    {
        User a, b;
        const QByteArray content = randomBytes(2 * int(kBlock));
        a.p->setSharedFiles({a.lib.add("values-test.iso", content)});
        a.p->start();
        b.p->start();
        FileHashes h;
        h.blake3 = mx::hash::Blake3::hash(content);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 10000);
        {
            std::unique_ptr<RangeSource> s(b.p->openSource("v", h, content.size(), sourceOf(a)));
            QVERIFY(s);
            const auto f = b.p->valuesForTests(h.blake3, content.size());
            QVERIFY(f);
            f->sizeProven = true;
            f->cv.insert(0, randomBytes(32));
        }
        QTest::qWait(1200);                            // a tick of the plugin
        const auto f = b.p->valuesForTests(h.blake3, content.size());
        QVERIFY(f);
        QVERIFY(f->sizeProven);
        QCOMPARE(f->cv.size(), 1);
        // bounded: the 32 files used last
        QList<QByteArray> roots;
        for (int i = 0; i < 40; ++i) {
            FileHashes x;
            x.blake3 = randomBytes(32);
            roots << x.blake3;
            std::unique_ptr<RangeSource> s(b.p->openSource("w", x, 1000, sourceOf(a)));
            QVERIFY(s);
        }
        int kept = 0;
        for (const QByteArray &r : std::as_const(roots)) kept += bool(b.p->valuesForTests(r, 1000));
        QCOMPARE(kept, 32);
        QVERIFY(b.p->valuesForTests(roots.last(), 1000));
        QVERIFY(!b.p->valuesForTests(roots.first(), 1000));
    }

    void wrongDataIsNeverDelivered()
    {
        User a, b;
        const QByteArray content = randomBytes(4 * int(kBlock));
        a.p->setSharedFiles({a.lib.add("ubuntu-test.iso", content)});
        a.p->start();
        b.p->start();
        FileHashes h;
        h.blake3 = mx::hash::Blake3::hash(content);
        // until the uploader has made its hash tree the file is not there
        Fetch *f = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 10000);
        a.lib.damaged = true;
        f = new Fetch(b.p->openSource("d", h, content.size(), sourceOf(a)), content.size(), kBlock, 3 * kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(f->s->state(), RangeSource::Failed, 20000);
        QCOMPARE(f->s->stateText(), QString("Sent wrong data"));
        // the final block first: only it proves the size (12.3, spec 334c62b), so the bad block then counts
        QCOMPARE(f->done, 3 * kBlock);
        QVERIFY(f->got.left(2 * kBlock) == content.left(2 * kBlock));
        QCOMPARE(f->got.mid(2 * kBlock, kBlock), QByteArray(kBlock, 0));
        QVERIFY(f->got.mid(3 * kBlock) == content.mid(3 * kBlock));
        // told about it, the uploader checks its copy and shares the file no more
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 5000);
        f->s->open();
        QTest::qWait(50);
        QCOMPARE(f->s->state(), RangeSource::Failed);
        QVERIFY(f->s->stateText().startsWith("Not used"));
        delete f;
        // a second bad block within a day: banned, also after a restart of the program
        QVERIFY(!b.p->node()->banned(a.p->node()->id()));
        a.p->setSharedFiles({a.lib.add("ubuntu-test.iso", content)});
        a.lib.damaged = false;
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 10000);
        a.lib.damaged = true;
        QTest::qWait(50);
        SourceHub::s_clockShift = 5 * 3600;                // past the 4 h it was not used as a source (12.3)
        b.make();                                          // the plugin again, with its profile
        b.p->start();
        f = new Fetch(b.p->openSource("d", h, content.size(), sourceOf(a)), content.size(), kBlock, 3 * kBlock);
        QTRY_VERIFY2_WITH_TIMEOUT(b.p->node()->banned(a.p->node()->id()), qPrintable(f->s->stateText()), 20000);
        delete f;
        b.make();
        b.p->start();
        QVERIFY(b.p->node()->banned(a.p->node()->id()));
        SourceHub::s_clockShift = 0;
        // a false size finds no use either
        User c;
        c.p->start();
        std::unique_ptr<Fetch> x(new Fetch(c.p->openSource("d", h, content.size() - 5, sourceOf(a)), 100, 100));
        QTRY_COMPARE_WITH_TIMEOUT(x->s->state(), RangeSource::Failed, 10000);
    }
    void queue()
    {
        Node::setSecondForTests(100);                  // a closed stream's slot is held 30 s: 3 s here (12.5)
        User a;
        const QByteArray content = randomBytes(3 * int(kBlock));
        a.p->setSharedFiles({a.lib.add("debian-test.iso", content)});
        a.p->start();
        FileHashes h;
        h.blake3 = mx::hash::Blake3::hash(content);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 10000);
        std::vector<std::unique_ptr<User>> users;
        std::vector<std::unique_ptr<RangeSource>> src;
        for (int i = 0; i < 5; ++i) {
            users.push_back(std::make_unique<User>());
            users.back()->p->start();
            src.emplace_back(users.back()->p->openSource("d", h, content.size(), sourceOf(a)));
            src.back()->open();
            QTRY_VERIFY_WITH_TIMEOUT(src.back()->state() == RangeSource::Ready || src.back()->state() == RangeSource::Queued, 10000);
        }
        QCOMPARE(src[3]->state(), RangeSource::Ready);     // four slots without the shared pool
        QCOMPARE(src[4]->state(), RangeSource::Queued);
        QCOMPARE(src[4]->stateText(), QString("Remotely Queued (1)"));
        src[0]->close();
        QTRY_COMPARE_WITH_TIMEOUT(src[4]->state(), RangeSource::Ready, 10000);
        src.clear();
    }
    void holePunching()
    {
        // a leaf that says it is behind a router, reached only through the index node as its relay
        IndexNode relay;
        const auto leafNode = [&] {
            Node::Options o;
            o.network = kNet;
            o.assumeClosed = true;
            auto n = std::make_unique<Node>(Identity::generate(), o);
            auto *s = new QUdpSocket;
            if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
            n->start(s);
            n->kad()->addSeed(relay.contact, true);
            return n;
        };
        auto leaf = leafNode(), other = leafNode();
        QTRY_COMPARE_WITH_TIMEOUT(leaf->relays().size(), 1, 10000);
        PeerAddr p;
        p.id = leaf->id();
        p.relays = leaf->relays();
        QuicConn *got = nullptr;
        bool called = false;
        other->reach(p, [&](QuicConn *c) { got = c; called = true; });
        QTRY_VERIFY_WITH_TIMEOUT(called, 20000);
        QVERIFY(got);
        QCOMPARE(got->peerId(), leaf->id());
        // spec 334c62b, 9.5: a relay declining (here one that declines for every target, as a hostile one may)
        // does not end the try: T's next listed relay is asked, with a nonce of its own
        IndexNode liar;
        liar.n->declinePunchesForTests(true);
        PeerAddr two = p;
        two.relays = {liar.contact, p.relays[0]};
        auto third = leafNode();
        got = nullptr;
        called = false;
        third->reach(two, [&](QuicConn *c) { got = c; called = true; });
        QTRY_VERIFY_WITH_TIMEOUT(called, 20000);
        QVERIFY(got);
        QCOMPARE(got->peerId(), leaf->id());
        // nobody holds a reservation under this ID
        called = false;
        p.id = randomBytes(16);
        other->reach(p, [&](QuicConn *c) { got = c; called = true; }, 8000);
        QTRY_VERIFY_WITH_TIMEOUT(called, 20000);
        QVERIFY(!got);
    }
    // fourth fix round, 10 (9.5 step 4): a dial to the relay's answer address that had no packet from T yet starts
    // again when the answer arrives (here T's address is silent: no packet ever comes)
    void dialRestartsOnTheAnswer()
    {
        QUdpSocket silent;
        QVERIFY(silent.bind(QHostAddress::LocalHost, 0));
        const Endpoint t = Endpoint::parse(QString("127.0.0.1:%1").arg(silent.localPort()));
        IndexNode relay;
        relay.n->answerPunchesForTests(t);
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        PeerAddr p;
        p.id = randomBytes(16);
        p.ep = t;                                      // dialled at once; the relay is asked 2 s later
        p.relays = {relay.contact};
        bool called = false;
        n.reach(p, [&](QuicConn *) { called = true; }, 6000);
        QTRY_COMPARE_WITH_TIMEOUT(n.redialsForTests(), 1, 8000);
        QTRY_VERIFY_WITH_TIMEOUT(called, 10000);
    }
    // third audit, transport 1 (4.6): T's direct address is silent, the relay's answer names its real one; when that
    // handshake completes, the one still running to the silent address is closed at once
    void dialClosesTheLosingHandshakes()
    {
        QUdpSocket silent;
        QVERIFY(silent.bind(QHostAddress::LocalHost, 0));
        const auto node = [] {
            Node::Options o;
            o.network = kNet;
            auto n = std::make_unique<Node>(Identity::generate(), o);
            auto *s = new QUdpSocket;
            if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
            n->start(s);
            return std::make_pair(std::move(n), s->localPort());
        };
        auto [t, port] = node();
        auto n = node().first;
        IndexNode relay;
        relay.n->answerPunchesForTests(Endpoint::parse(QString("127.0.0.1:%1").arg(port)));
        PeerAddr p;
        p.id = t->id();
        p.ep = Endpoint::parse(QString("127.0.0.1:%1").arg(silent.localPort()));
        p.relays = {relay.contact};
        QuicConn *got = nullptr;
        bool called = false;
        n->reach(p, [&](QuicConn *c) { got = c; called = true; }, 9000);
        QTRY_VERIFY_WITH_TIMEOUT(n->handshakesForTests() >= 1, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(called, 8000);
        QVERIFY(got);
        QTRY_COMPARE_WITH_TIMEOUT(n->handshakesForTests(), 0, 500);   // not left to its 10 s
    }
    // third audit, transport 2: a relay's BUSY (retry_after 600 s) holds for later dials to T too, not only for the
    // tries of one dial; a local address change ends the 30 min mark (9.5), not the BUSY
    void relayBusyHoldsAcrossDials()
    {
        IndexNode relay;
        relay.n->busyPunchesForTests(600);
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        PeerAddr p;
        p.id = randomBytes(16);
        p.relays = {relay.contact};
        bool called = false;
        n.reach(p, [&](QuicConn *) { called = true; }, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(called, 15000);
        QCOMPARE(relay.n->punchesForTests(), 1);        // tries 2 and 3 do not ask it
        QVERIFY(n.unreachableForTests(p.id));
        n.localSignal();
        QVERIFY(!n.unreachableForTests(p.id));
        called = false;
        n.reach(p, [&](QuicConn *) { called = true; }, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(called, 15000);
        QCOMPARE(relay.n->punchesForTests(), 1);        // nor does the next dial
    }
    // [ed3k-avail] the ed3k authors' finding 4 on 6.02 (5.6): a relay's BUSY without retry_after holds it 60 s, not 1 s
    // (Node::second() of 100 ms: 60 s are 6 s)
    void relayBusyWithoutRetryHolds60s()
    {
        Node::setSecondForTests(100);
        IndexNode relay;
        relay.n->busyPunchesForTests(0);
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        PeerAddr p;
        p.id = randomBytes(16);
        p.relays = {relay.contact};
        bool called = false;
        n.reach(p, [&](QuicConn *) { called = true; }, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(called, 15000);
        QCOMPARE(relay.n->punchesForTests(), 1);
        n.localSignal();                                // its dial marks gone, the relay's BUSY stays
        QTest::qWait(2000);                             // 20 s here: past the 1 s of 6.02
        called = false;
        n.reach(p, [&](QuicConn *) { called = true; }, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(called, 15000);
        QCOMPARE(relay.n->punchesForTests(), 1);        // still held
        QTest::qWait(5000);                             // past the 60 s
        n.localSignal();
        called = false;
        n.reach(p, [&](QuicConn *) { called = true; }, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(called, 15000);
        QCOMPARE(relay.n->punchesForTests(), 2);        // asked again
    }
    // third audit, transport 2 (9.5 step 4): a PROBE counts only with the nonce of the punch running, and only before
    // its answer or <= 5 s after; one PROBE source per family and punch. Seconds scaled: 8 s = 2 s, 5 s = 1.25 s
    void probeWindowPerPunch()
    {
        Node::setSecondForTests(250);
        QUdpSocket silent;
        QVERIFY(silent.bind(QHostAddress::LocalHost, 0));
        IndexNode relay;
        relay.n->answerPunchesForTests(Endpoint::parse(QString("127.0.0.1:%1").arg(silent.localPort())));
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        PeerAddr p;
        p.id = randomBytes(16);
        p.relays = {relay.contact};
        bool called = false;
        n.reach(p, [&](QuicConn *) { called = true; }, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(n.redialsForTests() + n.handshakesForTests() >= 1 && n.punchNoncesForTests(p.id).size() == 1, 5000);
        const quint64 first = n.punchNoncesForTests(p.id).first();
        const auto from = [](int i) { return Endpoint::parse(QString("127.0.0.%1:4999").arg(i)); };
        emit n.probeSeen(first ^ 2, from(20));          // a nonce it did not choose
        QCOMPARE(n.probeDialsForTests(), 0);
        QTest::qWait(1600);                             // past 5 s after the answer
        emit n.probeSeen(first, from(21));
        QCOMPARE(n.probeDialsForTests(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(n.punchNoncesForTests(p.id).size(), 2, 5000);   // the second try, a new punch
        emit n.probeSeen(first, from(22));              // the old punch's nonce
        QCOMPARE(n.probeDialsForTests(), 0);
        const quint64 second = n.punchNoncesForTests(p.id).last();
        emit n.probeSeen(second, from(23));
        emit n.probeSeen(second, from(24));             // the same family again in this punch
        QCOMPARE(n.probeDialsForTests(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(called, 20000);
        Node::setSecondForTests(1000);
    }
    // third audit, transport 3 (9.5 step 5): a caller's timeout (here 3 s) ends no punch: the three tries run on and
    // then T is marked unreachable for 30 min. Seconds scaled: a try's 8 s are 2 s
    void punchTriesOutliveTheCaller()
    {
        Node::setSecondForTests(250);
        QUdpSocket silent;
        QVERIFY(silent.bind(QHostAddress::LocalHost, 0));
        IndexNode relay;
        relay.n->answerPunchesForTests(Endpoint::parse(QString("127.0.0.1:%1").arg(silent.localPort())));
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        PeerAddr p;
        p.id = randomBytes(16);
        p.relays = {relay.contact};
        bool called = false;
        QuicConn *got = reinterpret_cast<QuicConn *>(1);
        n.reach(p, [&](QuicConn *c) { got = c; called = true; }, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(called, 5000);
        QVERIFY(!got);
        QVERIFY(!n.unreachableForTests(p.id));
        QTRY_VERIFY_WITH_TIMEOUT(n.unreachableForTests(p.id), 15000);
        QCOMPARE(relay.n->punchesForTests(), 3);
        Node::setSecondForTests(1000);
    }
    // 9.3 (SHOULD, fourth fix round, 10): a node starting as `unknown` takes no relay before its first reach test,
    // at most 60 s
    void relaysAfterTheFirstTest()
    {
        Node::Options o;                                // the public network: reach tests run
        o.testAnyAddress = true;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        QCOMPARE(n.nat(), Node::NatUnknown);
        QVERIFY(n.relaysHeldForTests());
        Node::s_nowShift += 61000;
        QVERIFY(!n.relaysHeldForTests());
        Node::s_nowShift -= 61000;
        Node::Options c;
        c.assumeClosed = true;                          // closed already: nothing to wait for
        Node m(Identity::generate(), c);
        auto *ms = new QUdpSocket;
        QVERIFY(ms->bind(QHostAddress::LocalHost, 0));
        m.start(ms);
        QVERIFY(!m.relaysHeldForTests());
    }
    // bootstrap.md 4.1 (spec 334c62b): a table that held a contact and is empty again: a rejoin after 5 min, then
    // 15 min doubling up to 6 h; started over once it holds 10
    void rejoinBackoff()
    {
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        Kad *k = n.kad();
        const Contact seed{randomBytes(16), Endpoint::parse("10.9.9.9:4680")};
        k->addSeed(seed, true);                         // the user's: never dropped
        const Contact c{randomBytes(16), Endpoint::parse("10.8.8.8:4680")};
        k->insertForTests(c);
        k->maintainForTests();
        k->removeForTests(c.id);                        // empty again
        k->maintainForTests();
        const auto dueIn = [&](qint64 want) { const qint64 in = k->nextFirstContactInForTests(); return in > want - 5000 && in <= want; };
        QVERIFY(dueIn(5 * 60000));
        qint64 wait = 15 * 60000;
        for (int i = 0; i < 7; ++i) {
            Node::s_nowShift += k->nextFirstContactInForTests() + 1;
            k->maintainForTests();
            QVERIFY2(dueIn(wait), qPrintable(QString::number(k->nextFirstContactInForTests())));
            wait = qMin<qint64>(2 * wait, 360 * 60000);
        }
        QCOMPARE(wait, 360 * 60000);
        Node::s_nowShift = 0;
    }
    void hostileRequests()
    {
        // whatever a peer sends after its Hello, the node answers or drops it and lives on
        IndexNode index;
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        PeerAddr p;
        p.id = index.contact.id;
        p.ep = index.contact.ep;
        QPointer<QuicConn> c;
        n.reach(p, [&](QuicConn *x) { c = x; });
        QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        int answers = 0, asked = 0;
        KadRequestMsg kr;
        kr.target = QByteArray(16, 't');
        kr.kind = 1;
        kr.store.emplace();
        const QList<QByteArray> seeds = {kr.encode(), QByteArray(), "\x0a\x10" + QByteArray(16, 'x'), QByteArray(3000, '\xff')};
        for (int i = 0; i < 600 && c; ++i) {
            QByteArray b = seeds[i % 4];
            if (!b.isEmpty() && i % 3) b[int(i * 7919 % b.size())] = char(i);
            ++asked;
            n.request(c, Msg(1 + i % 45), b, 5000, [&](int, const QByteArray &) { ++answers; });
            if (i % 20 == 19) QTRY_VERIFY_WITH_TIMEOUT(answers == asked, 20000);
        }
        QTRY_COMPARE_WITH_TIMEOUT(answers, asked, 20000);
        // spec 334c62b, 5: after more than 8 Error{MALFORMED} in a minute the index node closed the connection
        // (PROTOCOL); it lives on and takes a new one
        QVERIFY(asked < 600);
        QTRY_VERIFY_WITH_TIMEOUT(!c, 5000);
        n.reach(p, [&](QuicConn *x) { c = x; });
        QTRY_VERIFY_WITH_TIMEOUT(c && c->isReady(), 10000);
        // a record for an address or key that is not the sender's is refused
        KadRequestMsg lie;
        lie.target = QByteArray(16, 't');
        lie.kind = int(Kind::Source);
        lie.store.emplace();
        lie.store->source.emplace();
        lie.store->source->id = QByteArray(16, 'v');
        QByteArray reply;
        n.request(c, Msg::KadRequest, lie.encode(), 5000, [&](int, const QByteArray &b) { reply = b; });
        QTRY_VERIFY_WITH_TIMEOUT(!reply.isEmpty(), 5000);
        KadAnswerMsg a;
        QVERIFY(a.parse(reply));
        QCOMPARE(a.results.value(0), quint64(Rejected));
    }
    void nodeList()
    {
        IndexNode index;
        const auto id = Identity::generate();
        const auto list = [&](const QString &network, qint64 created, const QByteArray &nodes6 = {}, bool alg0 = false) {
            PbWriter b, f, g, z;
            b.num(1, quint64(created));
            b.bytes(2, packContacts({index.contact}, false));
            b.bytes(3, nodes6);
            b.bytes(5, H("ed3k v1 nodes net", netIdOf(network), 16));
            g.num(1, 1);
            g.bytes(2, id->sign("ed3k v1 nodes" + b.out));
            f.bytes(1, b.out);
            f.bytes(2, id->publicKey());
            f.alwaysBytes(3, g.out);
            if (alg0) {                                // a second signature, of algorithm 0
                z.bytes(2, QByteArray(64, 'x'));
                f.alwaysBytes(3, z.out);
            }
            return "ed3knod\1" + f.out;
        };
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const QByteArray good = list(kNet, now);
        User u;                                            // imported while the network is off, used at the start
        QCOMPARE(u.p->importServers(list("another network", now)), -1);
        QCOMPARE(u.p->importServers(list(kNet, now + 7200)), -1);
        QCOMPARE(u.p->importServers(list(kNet, now, QByteArray(33, 1))), -1);   // nodes6 not n x 34 B
        QCOMPARE(u.p->importServers(list(kNet, now, {}, true)), -1);            // a signature of algorithm 0
        QCOMPARE(u.p->importServers(list(kNet, now, QByteArray(34, 0))), 1);
        for (int i = 8; i < good.size(); ++i) {
            QByteArray bad = good;
            bad[i] = char(bad[i] ^ 4);
            QCOMPARE(u.p->importServers(bad), -1);         // signed: any change is seen
        }
        QCOMPARE(u.p->importServers(good), 1);
        u.p->start();
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->connectionTo(index.contact.id), 10000);
    }
    // 10.2: offline after 2 min of silence while 4 sites failed; nothing counts then; a second failure with no sign
    // of the network since the first is held; a resume from sleep voids the failures before it
    void offlineAndSleep()
    {
        Node::setSecondForTests(10);                   // 2 min are 1.2 s, 5 min 3 s
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        Kad *k = n.kad();
        k->setPassiveForTests();
        n.start(s);
        QList<Contact> c;
        for (int i = 1; i <= 6; ++i) {
            c << Contact{randomBytes(16), Endpoint::parse(QString("10.0.%1.1:4680").arg(i))};
            k->insertForTests(c.last());
        }
        QCOMPARE(k->contacts(), 6);
        k->heard();
        for (int i = 0; i < 4; ++i) k->failed(c[i]);
        QCOMPARE(k->failures(c[0].id), 1);
        QVERIFY(!k->offline());
        QTRY_VERIFY_WITH_TIMEOUT(k->offline(), 5000);
        QCOMPARE(k->failures(c[0].id), 0);             // counted since the network was last heard: void
        k->failed(c[4]);
        QCOMPARE(k->failures(c[4].id), 0);             // nothing counts while offline
        k->heard();
        QVERIFY(!k->offline());
        k->failed(c[5]);
        QTest::qWait(3300);                            // the retry, 5 min later, with nothing heard meanwhile
        k->failed(c[5]);
        k->maintainForTests();
        QCOMPARE(k->contacts(), 6);                    // held, not counted yet
        k->heard();
        QTRY_COMPARE_WITH_TIMEOUT(k->contacts(), 5, 5000);
        k->heard();
        for (int i = 0; i < 3; ++i) k->failed(c[i]);
        Kad::s_sleepForTests += 3500;                  // asleep: the clock that runs on in sleep jumps, the timer comes late
        QTest::qWait(2200);
        k->failed(c[3]);                               // one site since waking
        QTest::qWait(2500);                            // a tick of the 2 s timer comes meanwhile
        QVERIFY(!k->offline());
        Node::setSecondForTests(1000);
    }
    // 10.2: a contact due for maintenance is sent a KadRequest; an Error neither counts nor resets, and a completed
    // connection resets nothing
    void maintenanceAsks()
    {
        Node::Options ro;
        ro.network = kNet;
        ro.router = true;                              // in the test network its private address is open
        Node r(Identity::generate(), ro);
        auto *rs = new QUdpSocket;
        QVERIFY(rs->bind(QHostAddress::LocalHost, 0));
        r.start(rs);
        const Contact rc{r.id(), r.adopted()};
        Node::Options o;
        o.network = kNet;
        Node a(Identity::generate(), o), flood(Identity::generate(), o);
        for (Node *x : {&a, &flood}) {
            auto *s = new QUdpSocket;
            QVERIFY(s->bind(QHostAddress::LocalHost, 0));
            x->start(s);
        }
        a.kad()->addSeed(rc, true);
        QTRY_COMPARE_WITH_TIMEOUT(a.kad()->contacts(), 1, 10000);
        // the router is busy for this host: more than 600 requests in a minute
        QPointer<QuicConn> fc;
        flood.reach(PeerAddr{rc.id, rc.ep, {}}, [&](QuicConn *x) { fc = x; });
        QTRY_VERIFY_WITH_TIMEOUT(fc, 10000);
        int answers = 0;
        QHash<int, int> types;
        KadRequestMsg q;
        q.target = randomBytes(16);
        for (int sent = 0; sent < 1000 && !types.value(int(Msg::Error)); sent += 50) {
            for (int i = 0; i < 50; ++i)
                flood.request(fc, Msg::KadRequest, q.encode(), 5000, [&](int t, const QByteArray &) { ++answers; ++types[t]; });
            QTRY_COMPARE_WITH_TIMEOUT(answers, sent + 50, 10000);
        }
        QVERIFY(types.value(int(Msg::Error)) > 0);
        Node::setSecondForTests(10);                   // 5 min are 3 s
        a.kad()->failed(rc);
        QCOMPARE(a.kad()->failures(rc.id), 1);
        QTest::qWait(3100);                            // the next attempt counts again
        const int before = a.kad()->refreshes();
        a.kad()->ageForTests(61 * 60 * 1000);
        QTRY_VERIFY_WITH_TIMEOUT(a.kad()->refreshes() > before, 10000);
        QTest::qWait(1000);
        QCOMPARE(a.kad()->failures(rc.id), 1);         // BUSY: neither counted nor reset, though connected
        QVERIFY(a.connectionTo(rc.id));
        Node::setSecondForTests(1000);
    }
    // 10.3, 10.4: a store is judged over the answers other than BUSY or DECLINED (REJECTED and OLDER count, BUSY
    // alone does not); a lookup asks the one index node logged in to, beside the walk (11)
    void storeVerdicts()
    {
        IndexNode i1, i2;
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        n.start(s);
        for (IndexNode *i : {&i1, &i2}) {
            QPointer<QuicConn> c;
            n.reach(PeerAddr{i->contact.id, i->contact.ep, {}}, [&](QuicConn *x) { c = x; });
            QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        }
        QTRY_COMPARE_WITH_TIMEOUT(n.kad()->indexNodes().size(), 2, 10000);
        const auto store = [&](bool badRelays = false) {
            KadRequestMsg op;
            op.kind = int(Kind::Source);
            op.target = randomBytes(16);
            op.store.emplace();
            op.store->source = PeerRec();
            op.store->source->ep4 = n.adopted().wire();
            if (badRelays) op.store->source->relays4 = QByteArray(66, 0);   // 3 relays: REJECTED
            Kad::Result got;
            bool done = false;
            n.kad()->lookup(op, {}, [&](const Kad::Result &r) { got = r; done = true; });
            [&] { QTRY_VERIFY_WITH_TIMEOUT(done, 20000); }();
            return got;
        };
        const int before = i1.n->kad()->requestsAnswered() + i2.n->kad()->requestsAnswered();
        Kad::Result r = store();
        QCOMPARE(r.stored, 1);
        QCOMPARE(r.judged, 1);
        QCOMPARE(i1.n->kad()->requestsAnswered() + i2.n->kad()->requestsAnswered(), before + 1);   // one index node
        r = store(true);
        QCOMPARE(r.stored, 0);
        QCOMPARE(r.judged, 1);                         // REJECTED: any node would answer so; stored as far as it goes
        for (IndexNode *i : {&i1, &i2}) i->n->kad()->records()->maxRecords = 0;
        r = store();
        QVERIFY(r.anyResponsible);
        QCOMPARE(r.judged, 0);                         // BUSY alone: again in 10 min
    }
    // 10.3: a Peer with an endpoint or relay that is not acceptable is dropped whole; ip-diversity 2: a contact
    // removed for a Hello without ROUTER keeps other node IDs of its host out for 1 h; 10.3: a keyword with more
    // than 256 files goes in several Stores
    void peersTableAndParts()
    {
        PeerRec p;                                     // in a named network a local address is acceptable
        p.id = randomBytes(16);
        p.ep4 = Endpoint::parse("10.0.0.7:4680").wire();
        p.relays4 = Contact{randomBytes(16), Endpoint::parse("192.0.2.1:4680")}.wire();
        QVERIFY(!PeerAddr::from(p, true).usable());
        QVERIFY(!PeerAddr::from(p, true).ep.isValid());
        p.relays4 = Contact{randomBytes(16), Endpoint::parse("10.0.0.9:4680")}.wire();
        QVERIFY(PeerAddr::from(p, true).usable());
        QCOMPARE(PeerAddr::from(p, true).relays.size(), 1);
        p.relays4 += QByteArray(5, 0);                 // not n x 22 B
        QVERIFY(!PeerAddr::from(p, true).usable());
        p.relays4.clear();
        p.ep4 = Endpoint::parse("192.0.2.7:4680").wire();
        QVERIFY(!PeerAddr::from(p, true).usable());

        const auto id = Identity::generate();
        Node::Options ro;
        ro.network = kNet;
        ro.router = true;
        auto r = std::make_unique<Node>(id, ro);
        auto *rs = new QUdpSocket;
        QVERIFY(rs->bind(QHostAddress::LocalHost, 0));
        r->start(rs);
        Node::Options o;
        o.network = kNet;
        Node n(Identity::generate(), o);
        auto *ns = new QUdpSocket;
        QVERIFY(ns->bind(QHostAddress::LocalHost, 0));
        n.start(ns);
        n.kad()->addSeed({r->id(), r->adopted()}, true);
        QTRY_COMPARE_WITH_TIMEOUT(n.kad()->contacts(), 1, 10000);
        r.reset();                                     // the same node comes back, no longer a router
        ro.router = false;
        r = std::make_unique<Node>(id, ro);
        rs = new QUdpSocket;
        QVERIFY(rs->bind(QHostAddress::LocalHost, 0));
        r->start(rs);
        QTRY_VERIFY_WITH_TIMEOUT(!n.connectionTo(r->id()), 10000);
        QPointer<QuicConn> c;
        n.reach(PeerAddr{r->id(), r->adopted(), {}}, [&](QuicConn *x) { c = x; });
        QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(n.kad()->contacts(), 0, 10000);
        n.kad()->insertForTests({randomBytes(16), Endpoint::parse("127.0.0.1:4999")});
        QCOMPARE(n.kad()->contacts(), 0);              // another node ID of that host: not for 1 h

        User u;
        QList<SharedFile> files;
        for (int i = 0; i < 300; ++i) files << u.lib.add(QString("commonword %1.dat").arg(i, 4, 10, QChar('0')), randomBytes(100 + i));
        u.p->setSharedFiles(files);
        u.p->start();
        QTRY_COMPARE_WITH_TIMEOUT(u.p->publisher()->keywordParts("commonword"), QList<int>({256, 44}), 30000);
    }
    // 5.1, 5.2: an exchange the peer half-closed inside a frame header closes the connection PROTOCOL; a body
    // longer than the bytes left is answered Error{MALFORMED}
    void cutFrames()
    {
        Node::Options o;
        o.network = kNet;
        Node a(Identity::generate(), o), b(Identity::generate(), o);
        for (Node *x : {&a, &b}) {
            auto *s = new QUdpSocket;
            QVERIFY(s->bind(QHostAddress::LocalHost, 0));
            x->start(s);
        }
        QPointer<QuicConn> c;
        a.reach(PeerAddr{b.id(), b.adopted(), {}}, [&](QuicConn *x) { c = x; });
        QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        QuicStream *q = c->openStream();
        QVERIFY(q);
        FrameReader r;
        int type = 0;
        QByteArray body;
        connect(q, &QuicStream::readyRead, this, [&] { r.feed(q->readAll()); });
        q->write(QByteArray::fromHex("0a05616263"), true);
        QTRY_VERIFY_WITH_TIMEOUT(r.buffered() >= 4, 10000);
        QCOMPARE(r.next(&type, &body), FrameReader::Frame);
        ErrorMsg e;
        QCOMPARE(type, int(Msg::Error));
        QVERIFY(e.parse(body));
        QCOMPARE(e.code, Err::Malformed);
        int code = -2;
        connect(c, &QuicConn::closed, this, [&](int k, bool) { code = k; });
        QuicStream *q2 = c->openStream();
        QVERIFY(q2);
        q2->write(QByteArray::fromHex("0a"), true);
        QTRY_COMPARE_WITH_TIMEOUT(code, int(CloseProtocol), 10000);
    }
    // 9.2, 9.3: reach tests asked of sites in turn; a test that asked no prober is retried after 30 s doubling;
    // a new address is tested at once; as A up to 3 routers are asked, 3 s each
    void reachTests()
    {
        Node::Options o;
        o.network = kNet;
        o.testAnyAddress = true;
        Node n(Identity::generate(), o);
        std::unique_ptr<Node> as[2];
        auto *ns = new QUdpSocket;
        QVERIFY(ns->bind(QHostAddress::LocalHost, 0));
        n.start(ns);
        for (int i = 0; i < 2; ++i) {
            as[i] = std::make_unique<Node>(Identity::generate(), o);
            auto *s = new QUdpSocket;
            if (!s->bind(QHostAddress(QString("127.0.%1.1").arg(i + 1)), 0)) {
                delete s;
                QSKIP("needs the loopback addresses 127.0.1.1 and 127.0.2.1");
            }
            as[i]->start(s);
            for (int k = 1; k <= 3; ++k)                // routers that never answer
                as[i]->kad()->insertForTests({randomBytes(16), Endpoint::parse(QString("10.%1.%2.1:4680").arg(i + 1).arg(k))});
            QPointer<QuicConn> c;
            n.reach(PeerAddr{as[i]->id(), as[i]->adopted(), {}}, [&](QuicConn *x) { c = x; });
            QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        }
        n.askReachTestForTests();
        QTRY_VERIFY_WITH_TIMEOUT(as[0]->reachTestsForwarded() + as[1]->reachTestsForwarded() == 3, 15000);
        const int first = as[0]->reachTestsForwarded() == 3 ? 0 : 1;
        QTRY_COMPARE_WITH_TIMEOUT(n.testBackoff(), 60000, 15000);
        QVERIFY(n.nextReachTestIn() > 25000 && n.nextReachTestIn() <= 30000);
        n.askReachTestForTests();                       // the other site now
        QTRY_COMPARE_WITH_TIMEOUT(as[1 - first]->reachTestsForwarded(), 3, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(n.testBackoff(), 120000, 15000);
        QCOMPARE(as[first]->reachTestsForwarded(), 3);
        n.localSignal();                                // e.g. a new local address
        QVERIFY(n.nextReachTestIn() <= 0);
    }
    // IPv6 is not done: datagrams from an IPv6 address are not read, so no connection comes from there
    void ipv4Only()
    {
        Node::Options o;
        o.network = kNet;
        Node a(Identity::generate(), o), b(Identity::generate(), o);
        for (Node *x : {&a, &b}) {
            auto *s = new QUdpSocket;
            if (!s->bind(QHostAddress::LocalHostIPv6, 0)) {
                delete s;
                QSKIP("no IPv6 loopback here");
            }
            x->start(s);
        }
        bool done = false;
        QPointer<QuicConn> c;
        a.reach(PeerAddr{b.id(), Endpoint::from(QHostAddress::LocalHostIPv6, b.quic()->port()), {}}, [&](QuicConn *x) {
            c = x;
            done = true;
        }, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(done, 10000);
        QVERIFY(!c);
    }
    // 9.2 "Address moved": 3 new sites move the adopted endpoint only within 10 min after a local signal
    void addressMoved()
    {
        Node n(Identity::generate(), Node::Options());
        const Endpoint e1 = Endpoint::parse("203.0.113.5:4680"), e2 = Endpoint::parse("203.0.113.6:4680");
        for (const char *p : {"192.0.2.1:1", "198.51.100.1:1", "203.0.113.1:1"}) n.addReport(Endpoint::parse(p), e1);
        QCOMPARE(n.adopted(), e1);
        QTest::qWait(5);
        for (const char *p : {"198.18.0.1:1", "198.18.1.1:1", "198.19.0.1:1"}) n.addReport(Endpoint::parse(p), e2);
        QVERIFY(n.adopted() != e2);                    // 3 against 3: no lead
        QTest::qWait(5);
        n.localSignal();                               // e.g. the end of offline
        n.addReport(Endpoint::parse("198.18.0.1:1"), e2);
        QVERIFY(n.adopted() != e2);                    // spec 334c62b: all 3 newest arrived after the signal
        QTest::qWait(5);
        n.addReport(Endpoint::parse("198.18.1.1:1"), e2);
        n.addReport(Endpoint::parse("198.19.0.1:1"), e2);
        QCOMPARE(n.adopted(), e2);
        // fourth fix round, 10: a symmetric node (its ports vary) moves by the address
        Node s(Identity::generate(), Node::Options());
        int port = 5000;
        for (const char *p : {"192.0.2.1:1", "198.51.100.1:1", "203.0.113.1:1"})
            s.addReport(Endpoint::parse(p), Endpoint::parse(QString("203.0.113.5:%1").arg(++port)));
        QCOMPARE(s.nat(), Node::NatSymmetric);
        QVERIFY(!s.adopted().isValid());
        QTest::qWait(5);
        for (const char *p : {"198.18.0.1:1", "198.18.1.1:1", "198.19.0.1:1"})
            s.addReport(Endpoint::parse(p), Endpoint::parse(QString("203.0.113.6:%1").arg(++port)));
        QCOMPARE(s.nat(), Node::NatUnknown);           // 3 against 3 addresses: no lead
        QTest::qWait(5);
        s.localSignal();
        for (const char *p : {"198.18.0.1:1", "198.18.1.1:1", "198.19.0.1:1"})
            s.addReport(Endpoint::parse(p), Endpoint::parse(QString("203.0.113.6:%1").arg(++port)));
        QCOMPARE(s.nat(), Node::NatSymmetric);         // the old address's reports no longer count
    }
    // spec 334c62b, 10.4 "Storing many source records": the files of a start whose store time was not kept take first
    // deadlines spread, no burst ([small-611] 20 s a file, at most 4 h: 80 s here); a file shared later is due at once
    void startSpread()
    {
        Publisher::s_startSpread = 4 * 3600 * 1000;
        User a;
        QList<QByteArray> roots;
        QList<SharedFile> files;
        for (int i = 0; i < 4; ++i) {
            const QByteArray content = randomBytes(1000 + i);
            files << a.lib.add(QString("spread %1.bin").arg(i), content);
            roots << mx::hash::Blake3::hash(content);
        }
        a.p->setSharedFiles(files);
        a.p->start();
        QTRY_VERIFY_WITH_TIMEOUT(a.p->publisher()->sourceDueIn(roots.last()) != -1, 10000);
        QSet<qint64> dues;
        for (const QByteArray &r : std::as_const(roots)) {
            const qint64 in = a.p->publisher()->sourceDueIn(r);
            QVERIFY2(in > -60000 && in <= 4 * Publisher::s_spreadEach, qPrintable(QString::number(in)));
            dues.insert(in / 1000);
        }
        QVERIFY(dues.size() > 1);
        Publisher::s_startSpread = 0;
    }

    // spec 334c62b, 9.2 "Retention while quiet": reports older than 60 min no longer count, yet the endpoint
    // adopted last stays until another takes the lead
    void quietKeepsEndpoint()
    {
        Node n(Identity::generate(), Node::Options());
        const Endpoint e1 = Endpoint::parse("203.0.113.5:4680"), e2 = Endpoint::parse("203.0.113.6:4680");
        for (const char *p : {"192.0.2.1:1", "198.51.100.1:1", "203.0.113.1:1"}) n.addReport(Endpoint::parse(p), e1);
        QCOMPARE(n.adopted(), e1);
        n.ageForTests(61 * 60000);
        n.addReport(Endpoint::parse("198.18.0.1:1"), e2);
        QCOMPARE(n.adopted(), e1);                     // one report for another: no lead
        n.addReport(Endpoint::parse("198.18.1.1:1"), e2);
        n.addReport(Endpoint::parse("198.19.0.1:1"), e2);
        QCOMPARE(n.adopted(), e2);
        // fourth fix round, 10: a symmetric node (its ports vary) moves by the address
        Node s(Identity::generate(), Node::Options());
        int port = 5000;
        for (const char *p : {"192.0.2.1:1", "198.51.100.1:1", "203.0.113.1:1"})
            s.addReport(Endpoint::parse(p), Endpoint::parse(QString("203.0.113.5:%1").arg(++port)));
        QCOMPARE(s.nat(), Node::NatSymmetric);
        QVERIFY(!s.adopted().isValid());
        QTest::qWait(5);
        for (const char *p : {"198.18.0.1:1", "198.18.1.1:1", "198.19.0.1:1"})
            s.addReport(Endpoint::parse(p), Endpoint::parse(QString("203.0.113.6:%1").arg(++port)));
        QCOMPARE(s.nat(), Node::NatUnknown);           // 3 against 3 addresses: no lead
        QTest::qWait(5);
        s.localSignal();
        for (const char *p : {"198.18.0.1:1", "198.18.1.1:1", "198.19.0.1:1"})
            s.addReport(Endpoint::parse(p), Endpoint::parse(QString("203.0.113.6:%1").arg(++port)));
        QCOMPARE(s.nat(), Node::NatSymmetric);         // the old address's reports no longer count
    }
    // spec 334c62b, 9.2: once `open`, a node stays so after its evidence is older than 60 min, until testing
    // again ends it (lostReachabilityDespiteOldUnasked)
    void openStaysOpen()
    {
        Node n(Identity::generate(), Node::Options());
        n.unaskedForTests("site one");
        n.unaskedForTests("site two");
        QCOMPARE(n.nat(), Node::NatOpen);
        n.ageForTests(2 * 3600000);
        QCOMPARE(n.nat(), Node::NatOpen);
        QVERIFY(n.openEvidence());
    }
    // 4.6: at most 64 open connections with one host and 256 with one site
    void openConnectionsPerSite()
    {
        QList<Endpoint> open;
        for (int i = 0; i < 64; ++i) open << Endpoint::parse(QString("198.51.100.7:%1").arg(1000 + i));
        QVERIFY(Node::openLimitReached(open, Endpoint::parse("198.51.100.7:9"), false));
        QVERIFY(!Node::openLimitReached(open, Endpoint::parse("198.51.100.8:9"), false));
        open.clear();
        for (int i = 0; i < 256; ++i) open << Endpoint::parse(QString("198.51.100.%1:%2").arg(1 + i / 2).arg(1000 + i));
        QVERIFY(Node::openLimitReached(open, Endpoint::parse("198.51.100.200:9"), false));
        QVERIFY(!Node::openLimitReached(open, Endpoint::parse("192.0.2.1:9"), false));
        open.clear();
        for (int i = 0; i < 300; ++i) open << Endpoint::parse(QString("10.0.0.1:%1").arg(1000 + i));
        QVERIFY(!Node::openLimitReached(open, Endpoint::parse("10.0.0.1:9"), true));   // private, in a named network
    }
    // 11: an index node bounds the records of one publisher host and site over all targets, and all records
    void indexBoundOverAllTargets()
    {
        RecordStore st(false);
        st.maxPerHost = 5;
        st.maxPerSite = 12;
        st.maxRecords = 20;
        st.siteShare = 0;                              // the bounds alone here (the share: tst_ed3k_router siteShare)
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const auto put = [&](const char *from) {
            PeerRec p;
            return st.putSource(randomBytes(16), randomBytes(16), p, {}, Endpoint::parse(from), now);
        };
        for (int i = 0; i < 5; ++i) QCOMPARE(put("198.51.100.1:1"), Stored);
        QCOMPARE(put("198.51.100.1:2"), Rejected);     // the host's bound, over all targets
        for (int i = 0; i < 5; ++i) QCOMPARE(put("198.51.100.2:1"), Stored);
        QCOMPARE(put("198.51.100.3:1"), Stored);
        QCOMPARE(put("198.51.100.3:1"), Stored);
        QCOMPARE(put("198.51.100.3:1"), Rejected);     // the site's bound
        for (int i = 0; i < 8; ++i) QCOMPARE(put(qPrintable(QString("192.0.2.%1:1").arg(i + 1))), Stored);
        QCOMPARE(st.records(), 20);
        QCOMPARE(put("203.0.113.1:1"), BusyResult);    // full over all
        st.expire(now + 6 * 3600);
        QCOMPARE(st.records(), 0);
        QCOMPARE(put("198.51.100.1:1"), Stored);
    }
    void links()
    {
        const Contact c = parseNodeLink("ed3k:node?id=cf617f4479e97358c9d31741900a90ae&ep=8.8.4.4:4680");
        QCOMPARE(c.ep.toString(), QString("8.8.4.4:4680"));
        QCOMPARE(parseNodeLink(nodeLink(c)), c);
        for (const char *bad : {"", "ed3k:node?id=cf&ep=8.8.4.4:1", "ed3k:Node?id=cf617f4479e97358c9d31741900a90ae&ep=8.8.4.4:1",
                                "ed3k:node?id=cf617f4479e97358c9d31741900a90ae", "ed3k:node?id=cf617f4479e97358c9d31741900a90ae&ep=8.8.4.4:0",
                                "ed3k:node?id=cf617f4479e97358c9d31741900a90ag&ep=8.8.4.4:1",
                                "ed3k:node?id=cf617f4479e97358c9d31741900a90ae&ep=8.8.4.4:1&ep=8.8.8.8:1"})
            QVERIFY2(parseNodeLink(bad).id.isEmpty(), bad);
        PeerAddr p;
        p.id = c.id;
        p.ep = c.ep;
        p.relays = {c};
        const PeerAddr q = parsePeerUri(peerUri(p), false);
        QCOMPARE(q.id, p.id);
        QCOMPARE(q.ep, p.ep);
        QCOMPARE(q.relays, p.relays);
    }
    // 13.2 ed3k:file links: read strictly, written as the template. Second audit, answer 2: the ed3k:file link is
    // the only form written for a plain file; a magnet carries neither xt=urn:blake3 nor the link in xs (that is
    // for BitTorrent magnets with a manifest, torrent.md 7); both older forms are still read. Answer 5: no sz, no link
    void fileLinks()
    {
        using namespace mx::hash;
        const QByteArray empty = QByteArray::fromHex("af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");
        const QString b3 = "v4jutopv7gq2nicajxvdnxgjjgn4wjojvxarfn6mtkj4vza7gjra";
        ParsedLink l = parseLink("ED3K:file?sz=0&b3=" + b3 + "&dn=a+b%20c.txt&x=1&ed2k=31D6CFE0D16AE931B73C59D7E0C089C0");
        QVERIFY2(l.isValid(), qPrintable(l.error));
        QCOMPARE(l.kind, ParsedLink::Ed3k);
        QCOMPARE(l.hashes.blake3, empty);
        QCOMPARE(l.size, 0);
        QCOMPARE(l.name, QString("a+b c.txt"));       // + is a plus sign
        QCOMPARE(l.hashes.ed2k.toHex(), QByteArray("31d6cfe0d16ae931b73c59d7e0c089c0"));
        FileHashes h;
        h.blake3 = empty;
        h.ed2k = l.hashes.ed2k;
        const QString w = formatEd3kLink("a+b c.txt", 0, h);
        QCOMPARE(w, "ed3k:file?b3=" + b3 + "&sz=0&dn=a%2Bb%20c.txt&ed2k=31d6cfe0d16ae931b73c59d7e0c089c0");
        QVERIFY(parseLink(b3.toUpper().prepend("ed3k:file?sz=5&b3=") + "====").isValid());     // upper case, RFC padding
        QVERIFY(isFileLink(w));
        const QString ok = "ed3k:file?b3=" + b3 + "&sz=5";
        for (const QString &bad : QStringList{QString("ed3k:File?b3=%1&sz=5").arg(b3), QString("ed3k:file?B3=%1&sz=5").arg(b3),
                                   ok + "&b3=" + b3, ok + "&sz=5", ok + "&dn=a&dn=b", "ed3k:file?b3=" + b3,
                                   QString("ed3k:file?sz=5"), "ed3k:file?b3=" + b3 + "&sz=05", "ed3k:file?b3=" + b3 + "&sz=-5",
                                   "ed3k:file?b3=" + b3 + "&sz=+5", "ed3k:file?b3=" + b3 + "&sz=18446744073709551616",
                                   "ed3k:file?b3=" + b3.left(51) + "b&sz=5",           // bits beyond the length not 0
                                   "ed3k:file?b3=" + b3 + "==&sz=5",                   // padding not to a multiple of 8
                                   "ed3k:file?b3=" + b3.left(50) + "&sz=5", "ed3k:file?b3=" + b3.left(51) + "1&sz=5",
                                   ok + "&ed2k=31d6cfe0d16ae931b73c59d7e0c089c", ok + "&ed2k=31d6cfe0d16ae931b73c59d7e0c089cg",
                                   // spec 334c62b: a fragment, a bad percent escape, a value no UTF-8, size 0 of
                                   // another root than that of no bytes
                                   ok + "#x", ok + "&dn=a#b", ok + "&dn=a%2", ok + "&dn=a%zz", ok + "&dn=%ff%fe",
                                   "ed3k:file?b3=" + b3.left(51) + "q&sz=0"})
            QVERIFY2(!parseLink(bad).isValid(), qPrintable(bad));
        // spec 334c62b, 15: dn made safe as a file name
        QCOMPARE(parseLink(ok + "&dn=..%2F..%2Fetc%5Cx%01y").name, QString(".._.._etc_x_y"));
        QCOMPARE(parseLink(ok + "&dn=..").name, QString("_"));
        // written: the ed3k:file link; a magnet of the same hashes holds the ed2k hash only
        QCOMPARE(h.toEd3kLink("a+b c.txt", 0), w);
        QCOMPARE(h.toEd3kLink("x", -1), QString());                    // no size: no link (13.2)
        const QString m = h.toMagnet("x y", 1234);
        QVERIFY2(!m.contains("blake3") && !m.contains("xs=") && !m.contains("ed3k"), qPrintable(m));
        QVERIFY2(m.contains("xt=urn:ed2k:31d6cfe0d16ae931b73c59d7e0c089c0"), qPrintable(m));
        ParsedLink f;
        f.hashes.blake3 = empty;
        f.size = 1234;
        f.name = "x y";
        QVERIFY2(!formatMagnet(f).contains("blake3") && !formatMagnet(f).contains("xs="), qPrintable(formatMagnet(f)));
        f.size = -1;
        QVERIFY(!formatMagnet(f).contains("blake3"));
        // read: the forms written before, the root as xt and the link in xs
        l = parseLink("magnet:?xt=urn:blake3:" + empty.toHex() + "&xl=1234&xs=ed3k%3Afile%3Fb3%3D" + b3 + "%26sz%3D1234");
        QCOMPARE(l.hashes.blake3, empty);
        QCOMPARE(l.size, 1234);
        l = parseLink("magnet:?xs=ed3k%3Afile%3Fb3%3D" + b3 + "%26sz%3D99");
        QCOMPARE(l.hashes.blake3, empty);
        QCOMPARE(l.size, 99);
        l = parseLink("magnet:?xt=urn:blake3:" + empty.toHex() + "&xl=7");
        QCOMPARE(l.hashes.blake3, empty);
        QCOMPARE(l.size, 7);
        l = parseLink("magnet:?b3=" + b3 + "&sz=8");  // what the review names; read, not written
        QCOMPARE(l.hashes.blake3, empty);
        QCOMPARE(l.size, 8);
        // third audit, M2 (torrent.md 7): in a torrent's magnet xs is the link of the manifest, another file: kept as
        // given, never the file's root or size, whether xs comes before or after xt
        const QString btih = "0123456789abcdef0123456789abcdef01234567";
        const QString manifest = "ed3k%3Afile%3Fb3%3D" + b3 + "%26sz%3D0%26dn%3Dm";
        for (const QString &u : {"magnet:?xt=urn:btih:" + btih + "&xl=5000&xs=" + manifest, "magnet:?xs=" + manifest + "&xt=urn:btih:" + btih}) {
            l = parseLink(u);
            QVERIFY2(l.isValid(), qPrintable(u));
            QCOMPARE(l.hashes.btih.toHex(), btih.toLatin1());
            QVERIFY2(l.hashes.blake3.isEmpty(), qPrintable(u));
            QVERIFY(l.size != 0);
            QVERIFY(l.name != QString("m"));
            QCOMPARE(l.exactSources, QStringList({"ed3k:file?b3=" + b3 + "&sz=0&dn=m"}));
        }
        // review of 0862668, Low 4: so for a v2 torrent's magnet, xt=urn:btmh only
        const QString btmh = "1220" + QString(64, 'a');
        for (const QString &u : {"magnet:?xt=urn:btmh:" + btmh + "&xl=5000&xs=" + manifest, "magnet:?xs=" + manifest + "&xt=urn:btmh:" + btmh}) {
            l = parseLink(u);
            QVERIFY2(l.hashes.blake3.isEmpty(), qPrintable(u));
            QVERIFY(l.size != 0);
            QVERIFY(l.name != QString("m"));
        }
        // third audit: sz up to 2^64 - 1 is valid (13.2); 2^63 and more is no file this client can hold, and says so
        for (const QString &sz : {QString("9223372036854775808"), QString("18446744073709551615")}) {
            l = parseLink("ed3k:file?b3=" + b3 + "&sz=" + sz);
            QVERIFY(!l.isValid());
            QVERIFY2(l.error.contains("too large"), qPrintable(l.error));
        }
        QVERIFY(parseLink("ed3k:file?b3=" + b3 + "&sz=9223372036854775807").isValid());
        QVERIFY(parseLink("ed3k:file?b3=" + b3 + "&sz=18446744073709551616").error.contains("invalid sz"));
        l = parseLink("magnet:?b3=" + b3 + "&sz=9223372036854775808");
        QCOMPARE(l.size, -1);                           // not read as 0 or as a negative size
        // minor: a percent escape with a byte above 0x7F is invalid, without undefined behaviour
        QVERIFY(!parseLink(ok + "&dn=a%" + QChar(0xe9) + "1").isValid());
    }
};

QTEST_GUILESS_MAIN(TstEd3kNetwork)
#include "tst_ed3k_network.moc"

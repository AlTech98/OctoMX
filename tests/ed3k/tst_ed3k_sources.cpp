// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-avail] The sources of an ed3k download: every source found is used, also those behind a router that only a
// relay reaches; the row counts the sources that send; a source that starts sharing later is found within minutes;
// an uploader names the other peers of the file (source exchange, Protocol.md 12.1). Everything runs on this
// computer, in a named test network that cannot reach the public one, with generated data.
#include <QtTest/QtTest>

#include "ed3k_fake_up.h"
#include "ed3k_test_util.h"
#include "engine_env.h"
#include "core/download_request.h"
#include "mxhash/links.h"

namespace {

// an upload limit that lets 16 KiB through every 50 ms (320 KiB/s), and counts what went out
struct SlowUp : RateLimiter {
    QElapsedTimer clock;
    qint64 last = -1000, sent = 0, grewAt = -1;
    SlowUp() { clock.start(); }
    qint64 acquire(Dir d, qint64 bytes) override
    {
        if (d != Up) return bytes;
        if (clock.elapsed() - last < 50) return 0;
        last = clock.elapsed();
        const qint64 n = qMin<qint64>(bytes, 16 * 1024);
        sent += n;
        grewAt = clock.elapsed();
        return n;
    }
    void account(Dir, Net, qint64) override {}
    int limitBps(Dir d) const override { return d == Up ? 320 * 1024 : 0; }
};

// a user who shares `content`, its tree known (no first-start reading), the index node as its first node
void share(User &u, SlowUp *limit, const QByteArray &content, const QString &name, const IndexNode &index, bool closed)
{
    u.limiter = limit;
    u.make();
    const SharedFile f = u.lib.add(name, content);
    knownTree(u.dir.filePath("ed3k"), u.lib, f);
    u.p->setSharedFiles({f});
    u.p->start();
    if (closed) u.p->node()->setClosedForTests(true);          // behind a router: holds a relay, says so in its record
    u.p->addServer(nodeLink(index.contact), {});
}

bool named(const QList<QVariantList> &spy, const QByteArray &id)
{
    for (const QVariantList &e : spy)
        for (const SearchSource &s : e.value(1).value<QList<SearchSource>>())
            if (s.user.id == QString::fromLatin1(id.toHex())) return true;
    return false;
}

QSet<QString> namedIds(const QList<QVariantList> &spy)
{
    QSet<QString> l;
    for (const QVariantList &e : spy)
        for (const SearchSource &s : e.value(1).value<QList<SearchSource>>()) l << s.user.id;
    return l;
}

// a downloader written frame by frame: its own node, one file stream to an uploader, every frame it reads
struct RawPeer {
    struct In { int type; QByteArray body; };
    std::unique_ptr<Node> n;
    QPointer<QuicConn> c;
    QPointer<QuicStream> q;
    QList<In> in;
    FrameReader r;
    bool connectTo(Node *up)
    {
        Node::Options o;
        o.network = kNet;
        n = std::make_unique<Node>(Identity::generate(), o);
        auto *s = new QUdpSocket;
        if (!s->bind(QHostAddress::LocalHost, 0)) return false;
        n->start(s);
        const auto over = std::make_shared<bool>(false);
        n->reach(PeerAddr{up->id(), up->adopted(), {}}, [this, over](QuicConn *x) { c = x; *over = true; });
        (void)QTest::qWaitFor([over] { return *over; }, 30000);
        return bool(c);
    }
    void open(const FileRequestMsg &m)
    {
        q = c->openStream();
        QObject::connect(q, &QuicStream::readyRead, q, [this] {
            r.feed(q->readAll());
            int t = 0;
            QByteArray body;
            while (r.next(&t, &body) == FrameReader::Frame) in << In{t, body};
        });
        q->write(frame(Msg::FileRequest, m.encode()));
    }
    void send(const FileRequestMsg &m) { q->write(frame(Msg::FileRequest, m.encode())); }
    QList<FileStatusMsg> statuses() const
    {
        QList<FileStatusMsg> l;
        for (const In &i : in) {
            FileStatusMsg f;
            if (i.type == int(Msg::FileStatus) && f.parse(i.body)) l << f;
        }
        return l;
    }
    QSet<QByteArray> sourcesIn(const FileStatusMsg &f) const
    {
        QSet<QByteArray> s;
        for (const PeerRec &p : f.sources) s << p.id;
        return s;
    }
};

FileHashes rootOf(const QByteArray &content)
{
    FileHashes h;
    h.blake3 = mx::hash::Blake3::hash(content);
    return h;
}

} // namespace

class TstEd3kSources : public QObject {
    Q_OBJECT
private slots:
    void cleanup()
    {
        Node::setSecondForTests(1000);
        Node::s_nowShift = 0;
    }

    // One file, three users who share it: one reachable, two behind a router whose records name only their relay
    // (the index node). The engine downloads from all three at once, and the row says so: its count of sources
    // that send is never above the users that sent within the same 5 s, and reaches 3
    void threeSourcesAllUsed()
    {
        IndexNode index;
        const QByteArray content = randomBytes(24 * int(kBlock));
        const QString name = QStringLiteral("Big Buck Bunny sources.mkv");
        SlowUp la, lb, lc;
        User a, b, c;
        share(a, &la, content, name, index, false);
        share(b, &lb, content, name, index, true);
        share(c, &lc, content, name, index, true);
        QTRY_VERIFY_WITH_TIMEOUT(!b.p->node()->relays().isEmpty() && !c.p->node()->relays().isEmpty(), 20000);
        const QSet<QByteArray> closed{b.p->node()->id(), c.p->node()->id()};
        // the records of b and c as the index hands them out: no address, only the relay (a closed node whose own
        // address is not known, 10.3)
        int stripped = 0;
        index.n->kad()->answerHookForTests = [&](const KadRequestMsg &op, KadAnswerMsg *x) {
            if (op.kind != int(Kind::Source)) return;
            for (PeerRec &r : x->sources)
                if (closed.contains(r.id)) {
                    r.ep4.clear();
                    ++stripped;
                }
        };
        User d;
        d.p->start();
        d.p->addServer(nodeLink(index.contact), {});
        QTRY_COMPARE_WITH_TIMEOUT(d.p->status().state, ConnState::Connected, 10000);
        // the index holds the three records, b's and c's with their relay
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            QSignalSpy found(d.p.get(), &NetworkPlugin::sourcesFound);
            d.p->findSources("probe", rootOf(content), content.size(), name);
            const bool any = QTest::qWaitFor([&] { return !found.isEmpty(); }, 3000);
            d.p->stopFindSources("probe");
            if (!any) return false;
            int relayOnly = 0;
            for (const SearchSource &s : found[0][1].value<QList<SearchSource>>()) {
                const PeerAddr p = parsePeerUri(s.uri, true);
                relayOnly += !p.ep.isValid() && !p.relays.isEmpty();
            }
            return found[0][1].value<QList<SearchSource>>().size() == 3 && relayOnly == 2;
        }(), 30000);
        const int punchesBefore = index.n->punchesForTests();

        etest::Env env(QStringLiteral("ed3k-three"));
        env.settings.setValue(keys::ed3k::Enabled, true);
        EngineContext ctx;
        ctx.settings = &env.settings;
        ctx.db = env.db.get();
        ctx.uploads = env.uploads.get();
        ctx.plugins << d.p.get();
        ctx.profileDir = env.root;
        env.engine = std::make_unique<DownloadEngine>(ctx);
        env.engine->setTuning(env.tuning);
        env.engine->start();
        DownloadRequest r;                                             // from a search result: no address
        r.uri = mx::hash::formatEd3kLink(name, content.size(), rootOf(content));
        QString err;
        QVERIFY2(resolveDownloadRequest(r, &err), qPrintable(err));
        SearchSource hit;
        hit.net = Net::Ed3k;
        hit.uri = r.uri;
        r.sources << hit;
        const QString id = env.engine->download(r);
        QElapsedTimer t;
        t.start();
        int mostActive = 0, mostKnown = 0;
        QString over;
        const SlowUp *ups[] = {&la, &lb, &lc};
        while (env.info(id).state != TransferState::Completed && t.elapsed() < 90000) {
            QTest::qWait(100);
            const TransferInfo i = env.info(id);
            int sending = 0;
            for (const SlowUp *u : ups) sending += u->grewAt >= 0 && u->clock.elapsed() - u->grewAt < 5500;
            if (i.sourcesActive > sending && over.isEmpty())
                over = QString("%1 sources shown sending, %2 users sent").arg(i.sourcesActive).arg(sending);
            if (i.state != TransferState::Completed) {
                mostActive = qMax(mostActive, i.sourcesActive);
                mostKnown = qMax(mostKnown, i.sourcesTotal);
            }
        }
        QVERIFY2(env.info(id).state == TransferState::Completed, qPrintable(env.info(id).statusText));
        QVERIFY(etest::readFile(env.info(id).savePath) == content);
        qInfo("sent by the open user %lld, by the two behind a router %lld and %lld bytes; relayed punches %d; %lld ms",
              la.sent, lb.sent, lc.sent, index.n->punchesForTests() - punchesBefore, t.elapsed());
        QVERIFY2(stripped > 0, "the records were not handed out without an address");
        QVERIFY2(index.n->punchesForTests() - punchesBefore >= 2, "the users behind a router were not reached through their relay");
        QVERIFY2(la.sent >= kBlock && lb.sent >= kBlock && lc.sent >= kBlock, "not every source sent a block");
        QCOMPARE(mostKnown, 3);
        QCOMPARE(mostActive, 3);
        QVERIFY2(over.isEmpty(), qPrintable(over));
        env.engineDown(true);
    }

    // A download of a file of one block (588 bytes, the size the public instance saw stay on "Connecting...") from
    // a user who is reachable, and from one behind a router whose record names only its relay
    void smallFileStarts_data()
    {
        QTest::addColumn<bool>("closed");
        QTest::newRow("reachable") << false;
        QTest::newRow("behind a router") << true;
    }
    void smallFileStarts()
    {
        QFETCH(bool, closed);
        IndexNode index;
        const QByteArray content = randomBytes(588);
        const QString name = QStringLiteral("ubuntu-small-notes.txt");
        SlowUp la;
        User a;
        share(a, &la, content, name, index, closed);
        if (closed) QTRY_VERIFY_WITH_TIMEOUT(!a.p->node()->relays().isEmpty(), 20000);
        const QByteArray aid = a.p->node()->id();
        index.n->kad()->answerHookForTests = [&](const KadRequestMsg &op, KadAnswerMsg *x) {
            if (op.kind != int(Kind::Source) || !closed) return;
            for (PeerRec &r : x->sources) if (r.id == aid) r.ep4.clear();
        };
        QTRY_COMPARE_WITH_TIMEOUT(index.n->kad()->records()->sources(), 1, 20000);
        User d;
        d.p->start();
        d.p->addServer(nodeLink(index.contact), {});
        QTRY_COMPARE_WITH_TIMEOUT(d.p->status().state, ConnState::Connected, 10000);
        // a user behind a router may store its first record before it holds a relay; it stores it again with the
        // relay later (Publisher::addressChanged, up to 10 min after an earlier change): the test waits for that
        QElapsedTimer storedIn;
        storedIn.start();
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            QSignalSpy found(d.p.get(), &NetworkPlugin::sourcesFound);
            d.p->findSources("probe", rootOf(content), content.size(), name);
            const bool any = QTest::qWaitFor([&] { return !found.isEmpty(); }, 3000);
            d.p->stopFindSources("probe");
            return any;
        }(), 15 * 60000);
        qInfo("a usable record after %lld ms", storedIn.elapsed());
        etest::Env env(QStringLiteral("ed3k-small"));
        env.settings.setValue(keys::ed3k::Enabled, true);
        EngineContext ctx;
        ctx.settings = &env.settings;
        ctx.db = env.db.get();
        ctx.uploads = env.uploads.get();
        ctx.plugins << d.p.get();
        ctx.profileDir = env.root;
        env.engine = std::make_unique<DownloadEngine>(ctx);
        env.engine->setTuning(env.tuning);
        env.engine->start();
        DownloadRequest r;
        r.uri = mx::hash::formatEd3kLink(name, content.size(), rootOf(content));
        QString err;
        QVERIFY2(resolveDownloadRequest(r, &err), qPrintable(err));
        SearchSource hit;
        hit.net = Net::Ed3k;
        hit.uri = r.uri;
        r.sources << hit;
        const QString id = env.engine->download(r);
        QStringList seen;
        const bool done = QTest::qWaitFor([&] {
            const TransferInfo i = env.info(id);
            const QString t = i.statusText;
            if (seen.isEmpty() || seen.last() != t) seen << t;
            for (const TransferSource &s : i.sources) {
                const QString st = QStringLiteral("  source: ") + QString(s.statusText);
                if (!seen.contains(st)) seen << st;
            }
            return i.state == TransferState::Completed;
        }, 60000);
        qInfo().noquote() << "states:" << seen.join(QStringLiteral(" | "));
        QVERIFY2(done, qPrintable(QString(env.info(id).statusText)));
        QCOMPARE(etest::readFile(env.info(id).savePath), content);
        env.engineDown(true);
    }

    // A source that starts sharing five minutes into a download is found long before the 15 minutes the plugin
    // waited between lookups; and the lookups stay at least a minute apart (Node::second() of 100 ms: a minute
    // is 6 s here)
    void laterSourceFoundSoon()
    {
        Node::setSecondForTests(100);
        const qint64 minute = 60 * Node::second();
        IndexNode index;
        QList<qint64> asked;                                           // when the index answered a source lookup
        index.n->kad()->answerHookForTests = [&](const KadRequestMsg &op, KadAnswerMsg *) {
            if (op.kind == int(Kind::Source) && op.search) asked << Node::now();   // lookups, not the stores of sharers
        };
        const QByteArray content = randomBytes(3 * int(kBlock));
        const QString name = QStringLiteral("ubuntu-late-source.iso");
        SlowUp la, lb;
        User a, b, d;
        share(a, &la, content, name, index, false);
        QTRY_COMPARE_WITH_TIMEOUT(index.n->kad()->records()->sources(), 1, 20000);
        d.p->start();
        d.p->addServer(nodeLink(index.contact), {});
        QTRY_COMPARE_WITH_TIMEOUT(d.p->status().state, ConnState::Connected, 10000);
        QSignalSpy found(d.p.get(), &NetworkPlugin::sourcesFound);
        const qint64 start = Node::now();
        d.p->findSources("late", rootOf(content), content.size(), name);
        QTRY_VERIFY_WITH_TIMEOUT(named(found, a.p->node()->id()), 10000);
        QTest::qWait(int(5 * minute - (Node::now() - start)));
        share(b, &lb, content, name, index, false);
        QTRY_COMPARE_WITH_TIMEOUT(index.n->kad()->records()->sources(), 2, 20000);
        const qint64 appeared = Node::now() - start;
        const bool seen = QTest::qWaitFor([&] { return named(found, b.p->node()->id()); }, int(13 * minute));
        const qint64 at = Node::now() - start;
        QList<qint64> times, gaps;
        for (int i = 0; i < asked.size(); ++i) times << (asked[i] - start) * 1000 / minute;   // in 1/1000 min
        for (int i = 1; i < asked.size(); ++i) gaps << (asked[i] - asked[i - 1]) * 1000 / minute;
        qInfo() << "appeared at" << appeared * 1000 / minute << (seen ? "found at" : "not found by") << at * 1000 / minute
                << "(1/1000 min); lookups at:" << times;
        QVERIFY2(seen && at < 12 * minute, "the later source was not found before the 12th minute");
        for (qint64 g : std::as_const(gaps)) QVERIFY2(g >= 950, "two lookups less than a minute apart");
        // the engine asks again (Auto Find Sources) right after a lookup: no second one within the minute
        const int before = int(asked.size());
        d.p->findSources("late", rootOf(content), content.size(), name);
        QTest::qWait(int(minute / 3));
        QCOMPARE(int(asked.size()), before);
    }

    // Source exchange, the downloader's side (12.1): it asks for sources in its first FileRequest and takes the
    // ones the uploader names that are fit (10.3's checks), never itself nor the uploader
    void exchangeTakesNamedSources()
    {
        const QByteArray content = randomBytes(2 * int(kBlock));
        mx::ed3k::test::FakeUp up(content, kNet);
        mx::ed3k::test::FakeUp other(content, kNet);                         // a second source, only the uploader knows it
        User d;
        d.p->start();
        PeerRec good = other.addr().rec();
        good.id = other.n->id();
        PeerRec bad;                                               // an endpoint nobody can dial: dropped
        bad.id = randomBytes(16);
        bad.ep4 = Endpoint::parse("0.0.0.0:0").wire();
        PeerRec self = PeerAddr{d.p->node()->id(), d.p->node()->adopted(), {}}.rec();
        self.id = d.p->node()->id();
        PeerRec uploader = up.addr().rec();
        uploader.id = up.n->id();
        up.first = [&](Exchange *x, const FileRequestMsg &) {
            FileStatusMsg s;
            s.size = quint64(content.size());
            s.have = QByteArray();
            s.rank = 0;
            s.recheck = 0;
            s.sources = {good, bad, self, uploader};
            x->send(Msg::FileStatus, s.encode());
        };
        QSignalSpy found(d.p.get(), &NetworkPlugin::sourcesFound);
        d.p->findSources("x", rootOf(content), content.size(), "debian-test.iso");
        Fetch f(d.p->openSource("x", rootOf(content), content.size(), up.source()), content.size(), kBlock);
        QTRY_VERIFY_WITH_TIMEOUT(f.done == content.size() || !f.error.isEmpty(), 20000);
        QCOMPARE(f.error, QString());
        QVERIFY(!up.requests.isEmpty());
        QVERIFY2(up.requests[0].wantSources > 0, "no sources asked for");
        QTRY_VERIFY_WITH_TIMEOUT(named(found, other.n->id()), 5000);
        QCOMPARE(namedIds(found), QSet<QString>{QString::fromLatin1(other.n->id().toHex())});
        // asked again on the open stream after 10 minutes, not before
        const int asks = int(std::count_if(up.requests.cbegin(), up.requests.cend(), [](const FileRequestMsg &m) { return m.wantSources > 0; }));
        QTest::qWait(3000);
        QCOMPARE(int(std::count_if(up.requests.cbegin(), up.requests.cend(), [](const FileRequestMsg &m) { return m.wantSources > 0; })), asks);
        Node::s_nowShift += 11 * 60000;
        QTRY_COMPARE_WITH_TIMEOUT(int(std::count_if(up.requests.cbegin(), up.requests.cend(), [](const FileRequestMsg &m) { return m.wantSources > 0; })),
                                  asks + 1, 10000);
        // for a source of no running download nothing is asked (the engine's own sources)
    }

    // Source exchange, the uploader's side (12.1): it names the peers that asked it for this file within the last
    // hour and told it they hold a piece, never the asker; a later FileRequest is answered at most once per 10 min
    // (Node::second() of 20 ms: 10 min are 12 s)
    void exchangeNamesPeersWithParts()
    {
        Node::setSecondForTests(20);
        const qint64 minute = 60 * Node::second();
        User a;
        const QByteArray content = randomBytes(4 * int(kBlock));
        const SharedFile f = a.lib.add("debian-exchange.iso", content);
        knownTree(a.dir.filePath("ed3k"), a.lib, f);
        a.p->setSharedFiles({f});
        a.p->start();
        const QByteArray root = mx::hash::Blake3::hash(content);
        RawPeer holder, empty, asker;
        QVERIFY(holder.connectTo(a.p->node()));
        QVERIFY(empty.connectTo(a.p->node()));
        QVERIFY(asker.connectTo(a.p->node()));
        FileRequestMsg m;
        m.root = root;
        m.have = QByteArray(1, char(1));                               // piece 0
        holder.open(m);
        FileRequestMsg e;
        e.root = root;                                                 // tells nothing: holds nothing we know of
        empty.open(e);
        QTRY_VERIFY_WITH_TIMEOUT(!holder.statuses().isEmpty() && !empty.statuses().isEmpty(), 10000);
        FileRequestMsg w;
        w.root = root;
        w.wantSources = 10;
        w.have = QByteArray(1, char(1));
        asker.open(w);
        QTRY_VERIFY_WITH_TIMEOUT(!asker.statuses().isEmpty(), 10000);
        QCOMPARE(asker.sourcesIn(asker.statuses().first()), QSet<QByteArray>{holder.n->id()});
        const PeerAddr named = PeerAddr::from(asker.statuses().first().sources.first(), true);
        QVERIFY(named.usable());
        QCOMPARE(named.ep, holder.n->adopted());
        // the holder asks too: it learns of the asker (who holds piece 0), not of itself
        FileRequestMsg again;
        again.wantSources = 10;
        holder.send(again);
        QTRY_VERIFY_WITH_TIMEOUT(holder.statuses().size() >= 2 && !holder.statuses().last().sources.isEmpty(), 5000);
        QCOMPARE(holder.sourcesIn(holder.statuses().last()), QSet<QByteArray>{asker.n->id()});
        // the asker again at once: no answer within 10 min
        const int had = int(asker.statuses().size());
        asker.send(again);
        QTest::qWait(int(2 * minute));
        int withSources = 0;
        for (const FileStatusMsg &s : asker.statuses().mid(had)) withSources += !s.sources.isEmpty();
        QCOMPARE(withSources, 0);
        QTest::qWait(int(9 * minute));
        asker.send(again);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (const FileStatusMsg &s : asker.statuses().mid(had)) if (!s.sources.isEmpty()) return true;
            return false;
        }(), 5000);
    }

    // [ed3k2-604] the release blocker of 6.10: one ed3k source made the engine ask it for ranges it then gave back
    // as not available, thousands of times a second, the main thread at 100 %. An Ed3kSource that is known to hold
    // nothing the engine may ask (its map empty, or every piece it holds without values while it waits after a hash
    // BUSY) said so with an empty available(), which the engine reads as "not known: everything". Each case with one
    // source in a running download: the ranges given back as not available are counted over 3 s; where the source can
    // serve later, the download still completes (Node::second() of 100 ms: 60 s are 6 s)
    void notAvailableIsNoLoop_data()
    {
        QTest::addColumn<int>("blocks");
        QTest::addColumn<QByteArray>("have");
        QTest::addColumn<int>("hashBusy");
        QTest::addColumn<int>("retry");
        QTest::addColumn<int>("rank");             // a FileStatus queued at this rank after 1 s (0: none)
        QTest::addColumn<bool>("completes");
        QTest::newRow("holds nothing") << 2 << QByteArray(1, char(0)) << 0 << 0 << 0 << false;
        QTest::newRow("hash BUSY, complete source") << 6 << QByteArray() << 1 << 60 << 0 << true;
        QTest::newRow("hash BUSY for 2 h") << 6 << QByteArray() << 1 << 7200 << 0 << false;
        QTest::newRow("hash BUSY, partial source") << 20 << QByteArray(1, char(1)) << 1 << 60 << 0 << false;
        QTest::newRow("partial source") << 20 << QByteArray(1, char(1)) << 0 << 0 << 0 << false;
        QTest::newRow("queued after the slot") << 6 << QByteArray() << 1 << 60 << 2 << false;
    }
    void notAvailableIsNoLoop()
    {
        QFETCH(int, blocks);
        QFETCH(QByteArray, have);
        QFETCH(int, hashBusy);
        QFETCH(int, retry);
        QFETCH(int, rank);
        QFETCH(bool, completes);
        Node::setSecondForTests(100);
        const QByteArray content = randomBytes(blocks * int(kBlock));
        const QString name = QStringLiteral("ubuntu-desktop-loop.iso");
        mx::ed3k::test::FakeUp up(content, kNet);
        up.have = have;
        up.hashBusy = hashBusy;
        up.hashRetry = quint32(retry);
        IndexNode index;                                               // names the fake uploader as the source
        PeerRec rec = up.addr().rec();
        rec.id = up.n->id();
        index.n->kad()->answerHookForTests = [&](const KadRequestMsg &op, KadAnswerMsg *x) {
            if (op.kind == int(Kind::Source) && op.search) x->sources = {rec};
        };
        User d;
        d.p->start();
        d.p->addServer(nodeLink(index.contact), {});
        QTRY_COMPARE_WITH_TIMEOUT(d.p->status().state, ConnState::Connected, 10000);
        etest::Env env(QStringLiteral("ed3k-loop"));
        env.settings.setValue(keys::ed3k::Enabled, true);
        EngineContext ctx;
        ctx.settings = &env.settings;
        ctx.db = env.db.get();
        ctx.uploads = env.uploads.get();
        ctx.plugins << d.p.get();
        ctx.profileDir = env.root;
        env.engine = std::make_unique<DownloadEngine>(ctx);
        env.engine->setTuning(env.tuning);
        env.engine->start();
        DownloadRequest r;
        r.uri = mx::hash::formatEd3kLink(name, content.size(), rootOf(content));
        QString err;
        QVERIFY2(resolveDownloadRequest(r, &err), qPrintable(err));
        SearchSource hit;
        hit.net = Net::Ed3k;
        hit.uri = r.uri;
        r.sources << hit;
        const QString id = env.engine->download(r);
        // every give-back of the source, with the time it came
        QList<qint64> backs;
        QSet<RangeSource *> seen;
        QElapsedTimer t;
        t.start();
        const auto watch = [&] {
            for (RangeSource *s : env.engine->findChildren<RangeSource *>()) {
                if (seen.contains(s)) continue;
                seen << s;
                QObject::connect(s, &RangeSource::requestFinished, s, [&](qint64, qint64, bool ok, const QString &e) {
                    if (!ok && e == RangeSource::rangeNotAvailableError()) backs << t.elapsed();
                });
            }
        };
        const bool asked = QTest::qWaitFor([&] { return watch(), !up.streams.isEmpty(); }, 30000);
        QVERIFY2(asked, qPrintable(QString("%1; %2 sources").arg(QString(env.info(id).statusText)).arg(env.info(id).sources.size())));
        if (rank) {
            QTest::qWait(1000);
            up.status(up.streams.last(), false, quint32(rank), 0);
        }
        const qint64 from = t.elapsed();
        while (t.elapsed() - from < 3000) {
            watch();
            QTest::qWait(20);
        }
        const auto in = [&](qint64 a, qint64 b) { return int(std::count_if(backs.cbegin(), backs.cend(), [&](qint64 x) { return x >= a && x < b; })); };
        const int window = in(from, from + 3000);
        int most = 0;
        for (qint64 a = from; a < from + 3000; a += 250) most = qMax(most, in(a, a + 1000));
        const QString counts = QString("%1 ranges given back in 3 s, at most %2 in one second; %3 in all; source: %4")
                                   .arg(window).arg(most).arg(backs.size())
                                   .arg(env.info(id).sources.isEmpty() ? QString() : QString(env.info(id).sources.first().statusText));
        std::fprintf(stderr, "%s\n", qPrintable(counts));         // the engine's log handler takes qInfo
        // the source says what it can serve: nothing is asked that it gives back, but the one request under way at a
        // hash BUSY (the engine's own pause, tst_engine_serve notAvailableAgainPauses, would allow a few a second)
        QVERIFY2(window <= 1, qPrintable("the engine asks the source for what it gives back: " + counts));
        if (completes) {
            QTRY_VERIFY_WITH_TIMEOUT(env.info(id).state == TransferState::Completed, 30000);
            QCOMPARE(etest::readFile(env.info(id).savePath), content);
        }
        env.engineDown(true);
    }
};

QTEST_GUILESS_MAIN(TstEd3kSources)
#include "tst_ed3k_sources.moc"

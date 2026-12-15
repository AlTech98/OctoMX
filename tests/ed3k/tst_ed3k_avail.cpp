// SPDX-License-Identifier: GPL-3.0-or-later
// [ed3k-avail] How many sources a found file has: every keyword record of a search counted per file and
// publisher (Protocol.md 10.3 Paging, 10.7, 10.8; keyword-load.md 4). Storing nodes on this computer in a named
// test network that cannot reach the public one; their records are put in directly. Only generated data.
#include <QtTest/QtTest>

#include "ed3k_avail.h"
#include "ed3k_test_util.h"
#include "ed3k_words.h"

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
    RecordStore *store() const { return n->kad()->records(); }
};

Endpoint site(int s) { return Endpoint::parse(QString("198.18.%1.1:4680").arg(s)); }
const QString kWord = QStringLiteral("availword");
qint64 nowSec() { return QDateTime::currentSecsSinceEpoch(); }

// a keyword record of `who` for the file `root`, under kWord, with its own counts
SignedMsg record(const Identity &who, const QByteArray &root, const QString &name, quint32 sources = 1, quint32 partial = 0,
                 qint64 expires = 0)
{
    RecordMsg r;
    r.expires = quint64(expires ? expires : nowSec() + 3600);
    r.file.emplace();
    r.file->root = root;
    r.file->size = 1000;
    r.file->name = name;
    r.file->sources = sources;
    r.file->partial = partial;
    SignedMsg s;
    s.body = r.encode();
    s.sigs = {{1, who.sign(signedInput(Kind::Keyword, keywordTarget(kWord), s.body))}};
    return s;
}

bool put(Router &r, const Identity &who, const SignedMsg &s, int siteNo)
{
    return r.store()->putKeyword(keywordTarget(kWord), 0, s, who.publicKey(), site(siteNo), nowSec()) == Stored;
}

// one search of a user that knows the routers; every hit the plugin emitted, in order
struct Searched {
    QList<SearchHit> all;
    SearchHit last(const QByteArray &root) const
    {
        for (qsizetype i = all.size() - 1; i >= 0; --i)
            if (all[i].hashes.blake3 == root) return all[i];
        return {};
    }
    int seeds(const QByteArray &root) const { const SearchHit h = last(root); return h.sources.isEmpty() ? -1 : h.sources[0].seeds; }
    int peers(const QByteArray &root) const { const SearchHit h = last(root); return h.sources.isEmpty() ? -1 : h.sources[0].peers; }
    QList<int> seedsOverTime(const QByteArray &root) const
    {
        QList<int> l;
        for (const SearchHit &h : all) if (h.hashes.blake3 == root) l << h.sources.value(0).seeds;
        return l;
    }
    QSet<QString> uris(const QByteArray &root) const
    {
        QSet<QString> s;
        for (const SearchHit &h : all) if (h.hashes.blake3 == root) s << h.sources.value(0).uri;
        return s;
    }
};

Searched search(User &b, const std::vector<Router *> &rs, int maxResults = 1000)
{
    Searched out;
    b.p->start();
    for (Router *r : rs) b.p->addServer(nodeLink(r->contact), {});
    if (!QTest::qWaitFor([&] { return b.p->node()->kad()->contacts() == int(rs.size()); }, 20000)) {
        qWarning("contacts: %d of %d", b.p->node()->kad()->contacts(), int(rs.size()));
        return out;
    }
    QSignalSpy hits(b.p.get(), &NetworkPlugin::searchHits), done(b.p.get(), &NetworkPlugin::searchDone);
    SearchQuery q;
    q.id = 11;
    q.text = kWord + QStringLiteral(" sample");
    q.maxResults = maxResults;
    b.p->search(q);
    if (!QTest::qWaitFor([&] { return done.size() == 1; }, 30000)) qWarning("search not done");
    for (const auto &h : hits) out.all << h[1].value<QList<SearchHit>>();
    return out;
}

} // namespace

class TstEd3kAvail : public QObject {
    Q_OBJECT
private slots:
    // two publishers of one file at one node: 2 complete sources, not the first record's own 1
    void twoPublishersCountTwo()
    {
        Router r;
        const auto a = Identity::generate(), b2 = Identity::generate();
        const QByteArray root = randomBytes(32);
        QVERIFY(put(r, *a, record(*a, root, kWord + " sample one.dat"), 1));
        QVERIFY(put(r, *b2, record(*b2, root, kWord + " sample one.dat"), 2));
        User b;
        const Searched s = search(b, {&r});
        QCOMPARE(s.seeds(root), 2);
        QCOMPARE(s.peers(root), 2);
    }
    // one publisher's record returned by two responsible nodes: one source
    void onePublisherFromTwoNodes()
    {
        Router r1, r2;
        const auto a = Identity::generate();
        const QByteArray root = randomBytes(32);
        const SignedMsg one = record(*a, root, kWord + " sample two.dat");
        QVERIFY(put(r1, *a, one, 1));
        QVERIFY(put(r2, *a, one, 1));
        User b;
        int answered = 0;
        for (Router *r : {&r1, &r2})
            r->n->kad()->answerHookForTests = [&](const KadRequestMsg &m, KadAnswerMsg *x) { answered += m.search && !x->files.isEmpty(); };
        const Searched s = search(b, {&r1, &r2});
        QCOMPARE(answered, 2);                         // both nodes gave the record
        QCOMPARE(s.seeds(root), 1);
        QCOMPARE(s.peers(root), 1);
        QCOMPARE(b.p->availabilityForTests(11).duplicates(), 1);
        QCOMPARE(b.p->availabilityForTests(11).publishers(), 1);
    }
    // a record's own count is what its publisher knows: it counts when it is more than the publishers seen
    void ownClaimCounts()
    {
        Router r;
        const auto a = Identity::generate(), c = Identity::generate();
        const QByteArray root = randomBytes(32), other = randomBytes(32);
        QVERIFY(put(r, *a, record(*a, root, kWord + " sample three.dat", 5, 2), 1));
        QVERIFY(put(r, *a, record(*a, other, kWord + " sample four.dat", 1), 1));
        QVERIFY(put(r, *c, record(*c, other, kWord + " sample four.dat", 1), 2));
        User b;
        const Searched s = search(b, {&r});
        QCOMPARE(s.seeds(root), 5);
        QCOMPARE(s.peers(root), 7);
        QCOMPARE(s.seeds(other), 2);
    }
    // older publishers write 0 and 0 for their own complete file: one complete source; 0 and 3 is a publisher
    // that holds the file in part, and knows 3 such
    void zeroZeroIsComplete()
    {
        Router r;
        const auto a = Identity::generate(), c = Identity::generate();
        const QByteArray root = randomBytes(32);
        QVERIFY(put(r, *a, record(*a, root, kWord + " sample five.dat", 0, 0), 1));
        QVERIFY(put(r, *c, record(*c, root, kWord + " sample five.dat", 0, 3), 2));
        User b;
        const Searched s = search(b, {&r});
        QCOMPARE(s.seeds(root), 1);
        QCOMPARE(s.peers(root), 4);
    }
    // the second publisher's record is on the node's second page: the row shown after the first page is raised,
    // with the same link (so the search merges it into its row)
    void laterPageRaisesTheRow()
    {
        Router r;
        const auto a = Identity::generate(), c = Identity::generate(), filler = Identity::generate();
        const QByteArray root = randomBytes(32);
        QVERIFY(put(r, *a, record(*a, root, kWord + " sample six.dat"), 1));
        QVERIFY(put(r, *c, record(*c, root, kWord + " sample six.dat"), 2));
        for (int i = 0; i < 150; ++i) QVERIFY(put(r, *filler, record(*filler, randomBytes(32), kWord + QString(" sample filler %1.dat").arg(i)), 3));
        // a paging order with one of the two records on the first page and the other on the second
        const auto onFirst = [&] {
            KadAnswerMsg x;
            r.store()->findFiles(keywordTarget(kWord), {}, &x, nowSec());
            int n = 0;
            for (const SignedMsg &m : std::as_const(x.files)) {
                RecordMsg rec;
                n += rec.parse(m.body) && rec.file && rec.file->root == root;
            }
            return n;
        };
        int tries = 0;
        while (onFirst() != 1 && ++tries < 200) r.store()->setPageSaltForTests(randomBytes(32));
        QCOMPARE(onFirst(), 1);
        User b;
        const Searched s = search(b, {&r});
        QCOMPARE(s.seedsOverTime(root), (QList<int>{1, 2}));
        QCOMPARE(s.uris(root).size(), 1);
    }
    // a record whose signature does not hold adds nothing, nor one signed for another keyword's target, nor one
    // whose name has not the keyword searched (10.7: the searcher drops a failing record)
    void badRecordsAddNothing()
    {
        Router r;
        const auto a = Identity::generate(), c = Identity::generate(), d = Identity::generate();
        const QByteArray root = randomBytes(32);
        QVERIFY(put(r, *a, record(*a, root, kWord + " sample seven.dat"), 1));
        SignedMsg bad = record(*c, root, kWord + " sample seven.dat");
        bad.sigs[0].sig[5] = char(bad.sigs[0].sig[5] ^ 1);
        RecordMsg elsewhere;
        elsewhere.expires = quint64(nowSec() + 3600);
        elsewhere.file.emplace();
        elsewhere.file->root = root;
        elsewhere.file->size = 1000;
        elsewhere.file->name = kWord + " sample seven.dat";
        elsewhere.file->sources = 1;
        SignedMsg wrongWord;
        wrongWord.body = elsewhere.encode();
        wrongWord.sigs = {{1, d->sign(signedInput(Kind::Keyword, keywordTarget("otherword"), wrongWord.body))}};
        const auto e = Identity::generate();
        SignedMsg noWord = record(*e, root, "sample seven without it.dat");
        r.n->kad()->answerHookForTests = [&](const KadRequestMsg &m, KadAnswerMsg *x) {
            if (!m.search || x->files.isEmpty()) return;
            bad.key = quint32(x->keys.size());
            x->keys << c->publicKey();
            x->files << bad;
            wrongWord.key = quint32(x->keys.size());
            x->keys << d->publicKey();
            x->files << wrongWord;
            noWord.key = quint32(x->keys.size());
            x->keys << e->publicKey();
            x->files << noWord;
        };
        User b;
        const Searched s = search(b, {&r});
        QCOMPARE(s.seeds(root), 1);
        QCOMPARE(b.p->availabilityForTests(11).publishers(), 1);
    }
    // `sites` of a node counts only where a second node reports as many (keyword-load.md 4)
    void sitesNeedTwoNodes()
    {
        for (const bool second : {false, true}) {
            Router r1, r2;
            const auto a = Identity::generate();
            const QByteArray root = randomBytes(32);
            const SignedMsg one = record(*a, root, kWord + " sample eight.dat");
            QVERIFY(put(r1, *a, one, 1));
            QVERIFY(put(r2, *a, one, 1));
            const auto says = [](quint32 n) {
                return [n](const KadRequestMsg &m, KadAnswerMsg *x) {
                    if (!m.search) return;
                    x->sites.clear();
                    for (int i = 0; i < x->files.size(); ++i) x->sites << n;
                };
            };
            r1.n->kad()->answerHookForTests = says(9);
            r2.n->kad()->answerHookForTests = says(second ? 7 : 0);
            User b;
            const Searched s = search(b, {&r1, &r2});
            QCOMPARE(s.seeds(root), second ? 7 : 1);
        }
    }
    // the publishers remembered over a search are bounded: a further one counts for nothing
    void publishersBounded()
    {
        Router r;
        const QByteArray root = randomBytes(32);
        for (int i = 0; i < 3; ++i) {
            const auto p = Identity::generate();
            QVERIFY(put(r, *p, record(*p, root, kWord + " sample nine.dat"), i + 1));
        }
        User b;
        b.p->setPublisherBoundForTests(2);
        const Searched s = search(b, {&r});
        QCOMPARE(s.seeds(root), 2);
        QCOMPARE(b.p->availabilityForTests(11).over(), 1);
    }
    // the counting itself, without the network
    void countsAlone()
    {
        Availability v(3);
        const QByteArray f = randomBytes(32), k1 = randomBytes(32), k2 = randomBytes(32), k3 = randomBytes(32), k4 = randomBytes(32);
        QCOMPARE(v.add(f, k1, 100, "a", 1, 0), Availability::Took::New);
        QCOMPARE(v.add(f, k1, 100, "a", 1, 0), Availability::Took::Duplicate);
        QCOMPARE(v.add(f, k1, 99, "b", 9, 0), Availability::Took::Duplicate);     // older: not taken
        QCOMPARE(v.of(f).complete, 1);
        QCOMPARE(v.add(f, k1, 101, "c", 4, 0), Availability::Took::Newer);       // newer: its counts replace
        QCOMPARE(v.of(f).complete, 4);
        QCOMPARE(v.add(f, k2, 100, "d", 0, 0), Availability::Took::New);
        QCOMPARE(v.add(f, k3, 100, "e", 0, 2), Availability::Took::New);
        QCOMPARE(v.add(f, k4, 100, "f", 1, 0), Availability::Took::Over);
        const Availability::Count c = v.of(f);
        QCOMPARE(c.complete, 4);                       // the most of 2 complete publishers and the claim 4
        QCOMPARE(c.partial, 2);
        QCOMPARE(c.publishers, 3);
        QCOMPARE(v.duplicates(), 2);
        QCOMPARE(v.over(), 1);
    }
};

QTEST_GUILESS_MAIN(TstEd3kAvail)
#include "tst_ed3k_avail.moc"

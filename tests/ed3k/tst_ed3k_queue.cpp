// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: waiting in an uploader's queue and choosing sources (Protocol.md 12.3 to 12.5), against uploaders
// written here frame by frame, and against OctoMX's own uploader. Only generated data, on this computer.
#include <ctime>
#include <optional>

#include <QtCore/QScopeGuard>

#include "ui/kit/core_text.h"
#include "ui/kit/translation.h"
#include "ed3k_test_util.h"
#include "ed3k_fake_up.h"
#include "ed3k_tree.h"
#include "mxhash/blake3.h"
#ifdef MX_REV_CORE_LIMITER
#include "core/rate_limiter.h"   // [rev-timers-615] the real limiter
#endif

using namespace mx::ed3k::test;

namespace {

// fetches a file the way the engine does, from one source; requests one block after the other
struct Client {
    std::unique_ptr<RangeSource> s;
    QByteArray got;
    qint64 done = 0;
    QStringList errors;
    QList<RangeSource::State> states;
    explicit Client(RangeSource *src, qint64 size) : s(src), got(size, 0)
    {
        QObject::connect(src, &RangeSource::stateChanged, src, [this] { states << s->state(); });
        QObject::connect(src, &RangeSource::data, src, [this](qint64 off, const QByteArray &b) { got.replace(off, b.size(), b); });
        QObject::connect(src, &RangeSource::requestFinished, src, [this](qint64, qint64 len, bool ok, const QString &e) {
            if (ok) done += len;
            else errors << e;
        });
    }
    bool ready() const { return s->state() == RangeSource::Ready || s->state() == RangeSource::Busy; }
};

// asks as the engine does: what is missing, whenever the source is Ready, and again after a range went back
// (Range not available is no fault). Notes how long a request waited for its first byte (the engine ends one
// after 60 s without data)
struct Fetcher {
    RangeSource *s;
    QByteArray got;
    qint64 next = 0, size = 0;
    bool pending = false;
    QStringList faults;
    int returned = 0;
    QElapsedTimer clock;
    qint64 askedAt = -1, longest = 0;
    Fetcher(RangeSource *src, qint64 n) : s(src), got(n, 0), size(n)
    {
        clock.start();
        QObject::connect(src, &RangeSource::stateChanged, src, [this] { QTimer::singleShot(0, s, [this] { ask(); }); });
        QObject::connect(src, &RangeSource::data, src, [this](qint64 off, const QByteArray &b) {
            got.replace(off, b.size(), b);
            if (off == next) next += b.size();
            waited();
        });
        QObject::connect(src, &RangeSource::requestFinished, src, [this](qint64, qint64, bool ok, const QString &e) {
            pending = false;
            waited();
            if (!ok && e == RangeSource::rangeNotAvailableError()) ++returned;
            else if (!ok) faults << e;
            QTimer::singleShot(0, s, [this] { ask(); });
        });
    }
    void waited()
    {
        if (askedAt >= 0) longest = qMax(longest, clock.elapsed() - askedAt);
        askedAt = -1;
    }
    void ask()
    {
        if (pending || next >= size || (s->state() != RangeSource::Ready && s->state() != RangeSource::Busy)) return;
        pending = true;
        askedAt = clock.elapsed();
        s->request(next, size - next);
    }
    bool done() const { return next >= size; }
};

// a user's speed limits, nothing else
struct Limits : RateLimiter {
    int up = 0, down = 0;
    qint64 acquiredDown = 0, fileDown = 0;           // tokens taken for download, file bytes that came
    qint64 acquire(Dir d, qint64 bytes) override
    {
        if (d == Down) acquiredDown += bytes;
        return bytes;
    }
    void account(Dir, Net, qint64) override {}
    void accountTraffic(Dir d, Net, qint64, qint64 payload) override
    {
        if (d == Down) fileDown += payload;
    }
    int limitBps(Dir d) const override { return d == Up ? up : down; }
};

// an upload limit that lets 16 KiB through every 50 ms: a Block of 256 KiB takes 16 turns of the event loop
struct SlowUp : RateLimiter {
    qint64 chunk = 16 * 1024;
    QElapsedTimer clock;
    qint64 last = -1000;
    SlowUp() { clock.start(); }
    qint64 acquire(Dir d, qint64 bytes) override
    {
        if (d != Up) return bytes;
        if (clock.elapsed() - last < 50) return 0;
        last = clock.elapsed();
        return qMin<qint64>(bytes, chunk);
    }
    qint64 sent = 0;                                   // upload counted as traffic
    void account(Dir, Net, qint64) override {}
    void accountTraffic(Dir d, Net, qint64, qint64 bytes) override { sent += d == Up ? bytes : 0; }
    int limitBps(Dir d) const override { return d == Up ? 320 * 1024 : 0; }
};

// [timers-615] an upload limit as the core's: `rate` bytes a second, at most 100 ms of it saved; counts every ask.
// closed: nothing goes through (it still fills up)
struct Bucket : RateLimiter {
    qint64 rate = 512 * 1024;
    bool closed = false;
    int asks = 0;
    double tokens = 0;
    QElapsedTimer clock;
    qint64 lastNs = 0;
    Bucket() { clock.start(); }
    qint64 acquire(Dir d, qint64 bytes) override
    {
        if (d != Up) return bytes;
        ++asks;
        const qint64 now = clock.nsecsElapsed();
        tokens = qMin(double(rate) / 10, tokens + double(rate) * double(now - lastNs) / 1e9);
        lastNs = now;
        if (closed) return 0;
        const qint64 n = qBound<qint64>(0, qint64(tokens), bytes);
        tokens -= double(n);
        return n;
    }
    void account(Dir, Net, qint64) override {}
    int limitBps(Dir d) const override { return d == Up ? int(rate) : 0; }
};

// A downloader spoken to frame by frame: its own node, one file stream, every frame it reads (Blocks whole)
struct RawDown {
    struct In { int type; QByteArray body, raw; };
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
        // the session, Hellos exchanged (sessionReady), however long a slow machine takes: reach() gives up after 25 s
        const auto over = std::make_shared<bool>(false);
        n->reach(PeerAddr{up->id(), up->adopted(), {}}, [this, over](QuicConn *x) { c = x; *over = true; });
        (void)QTest::qWaitFor([over] { return *over; }, 30000);
        return bool(c);
    }
    void open(const QByteArray &root)
    {
        in.clear();
        r = FrameReader();
        q = c->openStream();
        QObject::connect(q, &QuicStream::readyRead, q, [this] {
            r.feed(q->readAll());
            for (;;) {
                if (!in.isEmpty() && in.last().type == int(Msg::Block)) {
                    BlockMsg b;
                    b.parse(in.last().body);
                    if (in.last().raw.size() < qsizetype(b.size)) {
                        in.last().raw += r.takeRaw(qint64(b.size) - in.last().raw.size());
                        if (in.last().raw.size() < qsizetype(b.size)) return;
                    }
                }
                int t = 0;
                QByteArray body;
                if (r.next(&t, &body) != FrameReader::Frame) return;
                in << In{t, body, {}};
            }
        });
        FileRequestMsg m;
        m.root = root;
        q->write(frame(Msg::FileRequest, m.encode()));
    }
    void ask(const QList<quint64> &offs)
    {
        BlockRequestMsg m;
        for (quint64 o : offs) {
            m.offset << o;
            m.length << quint64(kBlock);
        }
        q->write(frame(Msg::BlockRequest, m.encode()));
    }
    int lastRank() const                               // -1: no FileStatus yet
    {
        for (qsizetype i = in.size() - 1; i >= 0; --i) {
            FileStatusMsg f;
            if (in[i].type == int(Msg::FileStatus) && f.parse(in[i].body) && f.rank) return int(*f.rank);
        }
        return -1;
    }
    QByteArray lastHave() const                        // "none": no FileStatus with `have` yet
    {
        for (qsizetype i = in.size() - 1; i >= 0; --i) {
            FileStatusMsg f;
            if (in[i].type == int(Msg::FileStatus) && f.parse(in[i].body) && f.have) return *f.have;
        }
        return "none";
    }
    void send(Msg type, const QByteArray &body) { q->write(frame(type, body)); }
    quint32 lastRetry() const                       // retry_after of the last Error
    {
        for (qsizetype i = in.size() - 1; i >= 0; --i) {
            ErrorMsg e;
            if (in[i].type == int(Msg::Error) && e.parse(in[i].body)) return e.retryAfter;
        }
        return 0;
    }
    int errors(Err code) const
    {
        int k = 0;
        for (const In &i : in) {
            ErrorMsg e;
            k += i.type == int(Msg::Error) && e.parse(i.body) && e.code == code;
        }
        return k;
    }
    int of(Msg type) const
    {
        int k = 0;
        for (const In &i : in) k += i.type == int(type);
        return k;
    }
    bool pinged() const
    {
        for (const In &i : in) {
            FileStatusMsg f;
            if (i.type == int(Msg::FileStatus) && f.parse(i.body) && f.ping) return true;
        }
        return false;
    }
    qint64 payload() const                             // [timers-615] file bytes of every Block so far
    {
        qint64 k = 0;
        for (const In &i : in) k += i.type == int(Msg::Block) ? i.raw.size() : 0;
        return k;
    }
    int blocks(quint64 offset) const
    {
        int k = 0;
        for (const In &i : in) {
            BlockMsg b;
            k += i.type == int(Msg::Block) && b.parse(i.body) && b.offset == offset;
        }
        return k;
    }
};

// a shared file of `blocks` blocks at a started user; its root
QByteArray share(User &a, int blocks)
{
    const QByteArray content = randomBytes(blocks * int(kBlock));
    a.p->setSharedFiles({a.lib.add("debian-test.iso", content)});
    a.p->start();
    const QByteArray root = mx::hash::Blake3::hash(content);
    if (!QTest::qWaitFor([&] { return QFile::exists(a.dir.filePath("ed3k/trees/" + root.toHex())); }, 10000)) return {};
    return root;
}

// [rev-timers-615] review rows: N slot holders of one uploader under one upload limit. The bytes each one got in a
// window after a second of warming up, and the asks of the limiter in it
struct RevRun {
    QList<qint64> got;
    int asks = 0;
    double secs = 0, cpu = 0;                                  // cpu: seconds of the whole process (both sides)
    qint64 total() const { qint64 k = 0; for (qint64 g : got) k += g; return k; }
};
RevRun revRun(RateLimiter *lim, const std::function<int()> &asks, int peers, int windowMs)
{
    User a;
    a.limiter = lim;
    a.make();
    const QByteArray root = share(a, 16);
    if (root.isEmpty()) return {};
    std::vector<std::unique_ptr<RawDown>> d;
    for (int i = 0; i < peers; ++i) {
        auto x = std::make_unique<RawDown>();
        if (!x->connectTo(a.p->node())) return {};
        x->open(root);
        d.push_back(std::move(x));
    }
    for (auto &x : d)
        if (!QTest::qWaitFor([&] { return x->lastRank() == 0; }, 10000)) return {};
    QList<quint64> offs;
    for (int i = 0; i < 16; ++i) offs << quint64(i) * quint64(kBlock);
    for (auto &x : d) x->ask(offs);
    QTest::qWait(1000);
    QList<qint64> start;
    for (auto &x : d) start << x->payload();
    const int a0 = asks();
    const std::clock_t c0 = std::clock();
    QElapsedTimer t;
    t.start();
    QTest::qWait(windowMs);
    RevRun r;
    r.secs = double(t.elapsed()) / 1000;
    r.cpu = double(std::clock() - c0) / CLOCKS_PER_SEC;
    r.asks = asks() - a0;
    for (int i = 0; i < peers; ++i) r.got << d[size_t(i)]->payload() - start[i];
    return r;
}
void revPrint(const char *what, const RevRun &r, double limit)
{
    QStringList each;
    qint64 lo = LLONG_MAX, hi = 0;
    for (qint64 g : r.got) {
        each << QString::number(double(g) / 1024 / r.secs, 'f', 0);
        lo = qMin(lo, g);
        hi = qMax(hi, g);
    }
    qInfo("%s: %d uploads, KiB/s each [%s], total %.0f KiB/s of %.0f, smallest/largest %.2f, limiter asks/s %.0f, cpu %.2f s/s", what,
          int(r.got.size()), qPrintable(each.join(' ')), double(r.total()) / 1024 / r.secs, limit / 1024,
          hi ? double(lo) / double(hi) : 0.0, double(r.asks) / r.secs, r.cpu / r.secs);
}
// fair (no upload under 60 % of another's), and the limiter asked a few times per upload and retry, not for every
// few bytes (at most 500 asks a second per upload)
bool revFair(const RevRun &r)
{
    qint64 lo = LLONG_MAX, hi = 0;
    for (qint64 g : r.got) {
        lo = qMin(lo, g);
        hi = qMax(hi, g);
    }
    return hi > 0 && double(lo) >= 0.6 * double(hi);
}
bool revFewAsks(const RevRun &r) { return double(r.asks) / r.secs <= 500.0 * double(r.got.size()); }
#ifdef MX_REV_CORE_LIMITER
struct RevCore : mx::CoreRateLimiter {
    int asks = 0;
    RevCore() : mx::CoreRateLimiter(nullptr) { setLimitLan(true); }   // localhost is LAN: limited as well
    qint64 acquireFor(Dir d, Net net, qint64 bytes) override
    {
        if (d == Up && net == Net::Ed3k) ++asks;
        return mx::CoreRateLimiter::acquireFor(d, net, bytes);
    }
};
#endif

#ifdef MX_REV_CORE_LIMITER
// [rev-timers-615 r2] N slot holders of one file of `blocks` blocks under the core's limiter, each kept at 16 blocks
// asked (a new one for every one received), measured over `windowMs` after `warmMs`: each one's bytes, the asks, the
// process's cpu, and every ed3k upload byte (wire) per file byte
struct RevRun2 : RevRun { double wirePerFile = 0; };
RevRun2 revRun2(RevCore &c, int peers, int blocks, int warmMs, int windowMs)
{
    User a;
    a.limiter = &c;
    a.make();
    const QByteArray root = share(a, blocks);
    if (root.isEmpty()) return {};
    std::vector<std::unique_ptr<RawDown>> d;
    for (int i = 0; i < peers; ++i) {
        auto x = std::make_unique<RawDown>();
        if (!x->connectTo(a.p->node())) return {};
        x->open(root);
        d.push_back(std::move(x));
    }
    for (auto &x : d)
        if (!QTest::qWaitFor([&] { return x->lastRank() == 0; }, 10000)) return {};
    std::vector<int> asked(size_t(peers), 0), got(size_t(peers), 0);
    std::vector<qint64> done(size_t(peers), 0);                // bytes of the blocks received whole (let go of)
    const auto bytesOf = [&](int i) { return done[size_t(i)] + d[size_t(i)]->payload(); };
    const auto feed = [&] {
        for (int i = 0; i < peers; ++i) {
            RawDown &x = *d[size_t(i)];
            for (qsizetype k = 0; k < x.in.size();) {
                if (x.in[k].type == int(Msg::Block) && x.in[k].raw.size() == kBlock) {
                    done[size_t(i)] += kBlock;
                    ++got[size_t(i)];
                    x.in.removeAt(k);
                } else if (x.in[k].type != int(Msg::Block)) {
                    if (x.in[k].type == int(Msg::Error)) {
                        ErrorMsg e;
                        if (e.parse(x.in[k].body)) qWarning("revRun2: peer %d was sent error %d", i, int(e.code));
                    }
                    x.in.removeAt(k);
                } else {
                    ++k;
                }
            }
            QList<quint64> offs;
            while (asked[size_t(i)] - got[size_t(i)] < 16 && asked[size_t(i)] < blocks) offs << quint64(asked[size_t(i)]++) * quint64(kBlock);
            if (!offs.isEmpty()) x.ask(offs);
        }
    };
    QTimer t0;
    QObject::connect(&t0, &QTimer::timeout, &t0, feed);
    feed();
    t0.start(5);
    QTest::qWait(warmMs);
    QList<qint64> start;
    for (int i = 0; i < peers; ++i) start << bytesOf(i);
    const int a0 = c.asks;
    const qint64 w0 = c.total(RateLimiter::Up, Net::Ed3k);
    const std::clock_t c0 = std::clock();
    QElapsedTimer t;
    t.start();
    QTest::qWait(windowMs);
    RevRun2 r;
    r.secs = double(t.elapsed()) / 1000;
    r.cpu = double(std::clock() - c0) / CLOCKS_PER_SEC;
    r.asks = c.asks - a0;
    for (int i = 0; i < peers; ++i) r.got << bytesOf(i) - start[i];
    r.wirePerFile = double(c.total(RateLimiter::Up, Net::Ed3k) - w0) / double(qMax<qint64>(1, r.total()));
    t0.stop();
    for (auto &x : d) x->in.clear();
    return r;
}
#endif

} // namespace

class TstEd3kQueue : public QObject {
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
    static FileHashes hashesOf(const QByteArray &root)
    {
        FileHashes h;
        h.blake3 = root;
        return h;
    }
private slots:
    void cleanup()
    {
        Ed3kSource::setPartBlocksForTests(4096);        // our reviewer: reset even when a test fails half way
        Node::setSecondForTests(1000);
        SourceHub::s_clockShift = 0;
        Node::s_nowShift = 0;
    }

    // Bug 1: sent away with `recheck`, the downloader waits in the queue and comes back then, with `brief`
    void comesBackAtRecheck()
    {
        Node::setSecondForTests(2);                    // 1,800 s are 3.6 s here
        FakeUp up(randomBytes(3 * int(kBlock)));
        int streams = 0;
        up.first = [&](Exchange *x, const FileRequestMsg &) {
            if (++streams == 1) {
                up.status(x, true, 5, 600);            // below 1,800: read as 1,800
                x->stream()->finish();
            } else {
                up.grant(x, true);
            }
        };
        User b;
        b.p->start();
        Client c(b.p->openSource("d", hashesOf(up.root), up.content.size(), up.source()), up.content.size());
        c.s->open();
        QTRY_COMPARE_WITH_TIMEOUT(c.s->stateText(), QString("Remotely Queued (5)"), 10000);
        // [ed3k-12] the state is a typed text: the Sources panel shows it in the user's language, the number kept
        const TypedNode *typed = c.s->stateTyped().node();
        QVERIFY(typed && typed->type == TypedNode::Type::Template && typed->text == QLatin1String("Remotely Queued (%1)"));
        ui::translation::setLanguage(QStringLiteral("it"));
        ui::coretext::clearCache();
        QCOMPARE(ui::coreText(c.s->stateTyped()), QStringLiteral("In coda remota (5)"));
        ui::translation::setLanguage(QStringLiteral("en"));
        ui::coretext::clearCache();
        QCOMPARE(c.s->descriptor().extra.value("queueRank").toInt(), 5);
        QTest::qWait(500);                             // the uploader closed the stream: still queued
        QCOMPARE(c.s->state(), RangeSource::Queued);
        QVERIFY(!c.states.contains(RangeSource::Failed));
        const qint64 wait = static_cast<Ed3kSource *>(c.s.get())->comeBackIn();
        QVERIFY2(wait > 2000 && wait <= 3600, qPrintable(QString::number(wait)));
        QCOMPARE(up.requests.size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 15000);
        QCOMPARE(up.requests.size(), 2);
        QVERIFY(up.requestAt[1] - up.requestAt[0] >= 3400);
        QVERIFY(up.requests[1].brief);                 // name and size are known
        QCOMPARE(up.requests[1].root, up.root);
    }

    // Bug 1: BUSY with `retry_after`: not sooner than it says, and waiting meanwhile
    void busyRetryAfter()
    {
        Node::setSecondForTests(10);
        FakeUp up(randomBytes(2 * int(kBlock)));
        up.first = [&](Exchange *x, const FileRequestMsg &) {
            if (up.requests.size() == 1) x->error(Err::Busy, 150);   // 1.5 s here
            else up.grant(x, true);
        };
        User b;
        b.p->start();
        Client c(b.p->openSource("d", hashesOf(up.root), up.content.size(), up.source()), up.content.size());
        c.s->open();
        QTRY_COMPARE_WITH_TIMEOUT(up.requests.size(), 1, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(c.s->state(), RangeSource::Queued, 5000);
        QTest::qWait(700);
        QCOMPARE(c.s->state(), RangeSource::Queued);
        QCOMPARE(up.requests.size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
        QVERIFY(up.requestAt[1] - up.requestAt[0] >= 1400);
        QVERIFY(!c.states.contains(RangeSource::Failed));
    }

    // Bug 1: a SlotOffer is taken by the download that waits there; one from a node we are not queued at is DENIED
    void slotOffer()
    {
        Node::setSecondForTests(1000);                 // no come-back during the test
        FakeUp up(randomBytes(2 * int(kBlock)));
        up.first = [&](Exchange *x, const FileRequestMsg &) {
            up.status(x, true, 3, 3600);
            x->stream()->finish();
        };
        User b;
        b.p->start();
        Client c(b.p->openSource("d", hashesOf(up.root), up.content.size(), up.source()), up.content.size());
        c.s->open();
        QTRY_COMPARE_WITH_TIMEOUT(c.s->stateText(), QString("Remotely Queued (3)"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(up.conn && up.conn->isReady(), 5000);
        QPointer<Exchange> x = up.offer();
        QVERIFY(x);
        QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
        QCOMPARE(up.requests.size(), 2);
        QCOMPARE(up.requests[1].root, up.root);
        QVERIFY(up.errors.isEmpty());
        c.s->request(0, kBlock);                       // the slot works on the offer's exchange
        QTRY_COMPARE_WITH_TIMEOUT(c.done, kBlock, 10000);
        QVERIFY(c.got.left(kBlock) == up.content.left(kBlock));

        // an uploader nobody waits at
        FakeUp other(randomBytes(int(kBlock)));
        QPointer<QuicConn> oc;
        other.n->reach(PeerAddr{b.p->node()->id(), b.p->node()->adopted(), {}}, [&](QuicConn *k) { oc = k; });
        QTRY_VERIFY_WITH_TIMEOUT(oc && oc->isReady(), 10000);
        other.conn = oc;
        QVERIFY(other.offer());
        QTRY_COMPARE_WITH_TIMEOUT(other.errors.size(), 1, 10000);
        QCOMPARE(other.errors[0], int(Err::Denied));
        // queued there once, but the download has gone: NOT_FOUND, and the entry is removed
        c.s->close();
        c.s.reset();
        QVERIFY(up.offer());
        QTRY_COMPARE_WITH_TIMEOUT(up.errors.size(), 1, 10000);
        QCOMPARE(up.errors[0], int(Err::NotFound));
    }

    // Bug 6: two downloads at one uploader share one file stream; the second waits for its turn
    void oneStreamPerUploader()
    {
        User a, b;
        const QByteArray one = randomBytes(2 * int(kBlock)), two = randomBytes(3 * int(kBlock));
        a.p->setSharedFiles({a.lib.add("debian-one.iso", one), a.lib.add("debian-two.iso", two)});
        a.p->start();
        b.p->start();
        const QByteArray r1 = mx::hash::Blake3::hash(one), r2 = mx::hash::Blake3::hash(two);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + r1.toHex()))
                                 && QFile::exists(a.dir.filePath("ed3k/trees/" + r2.toHex())), 10000);
        Client c1(b.p->openSource("d1", hashesOf(r1), one.size(), sourceOf(a)), one.size());
        Client c2(b.p->openSource("d2", hashesOf(r2), two.size(), sourceOf(a)), two.size());
        c1.s->open();
        c2.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready(), 10000);
        QCOMPARE(c2.s->state(), RangeSource::Connecting);     // no remote queue: Auto Enter Queue does not close it
        QVERIFY(c2.s->stateText().startsWith("Waiting"));
        QCOMPARE(c2.s->descriptor().extra.value("queueRank").toInt(), 0);   // no position: Auto Enter Queue leaves it
        c1.s->request(0, one.size());
        QTRY_COMPARE_WITH_TIMEOUT(c1.done, one.size(), 10000);
        QVERIFY(c1.got == one);
        QTest::qWait(300);
        QVERIFY(c1.ready());                           // never replaced by the other download's stream
        QVERIFY(!c1.states.contains(RangeSource::Failed));
        c1.s->close();                                 // the first download is complete: the turn goes on
        QTRY_VERIFY_WITH_TIMEOUT(c2.ready(), 10000);
        c2.s->request(0, two.size());
        QTRY_COMPARE_WITH_TIMEOUT(c2.done, two.size(), 10000);
        QVERIFY(c2.got == two);
    }

    // review of 7a1cfb8, 1: two downloads queued at one uploader do not swap the stream; only a slot with nothing
    // asked goes to a download that waits for it. 5: an offer while the turn is handed on is the next one's.
    void queuedDownloadsKeepTheirStream()
    {
        Node::setSecondForTests(100);                  // 5 s are 0.5 s
        FakeUp up(randomBytes(2 * int(kBlock)));
        up.first = [&](Exchange *x, const FileRequestMsg &) { up.status(x, true, 3, 0); };   // queued, stays connected
        User b;
        b.p->start();
        Client c1(b.p->openSource("d1", hashesOf(up.root), up.content.size(), up.source()), up.content.size());
        Client c2(b.p->openSource("d2", hashesOf(randomBytes(32)), up.content.size(), up.source()), up.content.size());
        c1.s->open();
        c2.s->open();
        QTRY_COMPARE_WITH_TIMEOUT(c1.s->stateText(), QString("Remotely Queued (3)"), 10000);
        QCOMPARE(c2.s->state(), RangeSource::Connecting);
        QTest::qWait(3000);
        QCOMPARE(up.requests.size(), 1);               // never given away while queued
        QCOMPARE(c1.s->stateText(), QString("Remotely Queued (3)"));
        QVERIFY(c2.s->stateText().startsWith("Waiting"));
        // the first download ends; before the second hears of its turn, the uploader's offer comes: it takes it
        auto *s2 = static_cast<Ed3kSource *>(c2.s.get());
        QuicConn *conn = b.p->node()->connectionTo(up.n->id());
        QVERIFY(conn);
        c1.s->close();
        QuicStream *q = conn->openStream();            // stands for the offer's exchange
        auto *x = new Exchange(q, q);
        PbWriter w;
        w.bytes(1, up.root);
        b.p->hub()->slotOffer(x, conn, w.out);
        QVERIFY(s2->hasStream());
        QTRY_COMPARE_WITH_TIMEOUT(up.requests.size(), 2, 5000);
    }

    // review of 7a1cfb8, 2: queued, a lost connection is no failure: back later; an offer for a file a download
    // still wants is taken also when the engine let its source go
    void offerAfterTheSourceWentAway()
    {
        Node::setSecondForTests(1000);
        FakeUp up(randomBytes(2 * int(kBlock)));
        up.first = [&](Exchange *x, const FileRequestMsg &) { up.status(x, true, 2, 0); };
        User b;
        b.p->start();
        const FileHashes h = hashesOf(up.root);
        auto c = std::make_unique<Client>(b.p->openSource("d", h, up.content.size(), up.source()), up.content.size());
        c->s->open();
        QTRY_COMPARE_WITH_TIMEOUT(c->s->stateText(), QString("Remotely Queued (2)"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(up.conn && up.conn->isReady(), 5000);
        up.conn->close(CloseNormal);
        QTRY_VERIFY_WITH_TIMEOUT(static_cast<Ed3kSource *>(c->s.get())->comeBackIn() > 0, 5000);
        QCOMPARE(c->s->state(), RangeSource::Queued);
        QVERIFY(!c->states.contains(RangeSource::Failed));
        // the engine lets the source go; the download still wants the file
        c.reset();
        b.p->findSources("d", h, up.content.size(), "debian-test.iso");
        // the engine opens a known source that failed some seconds after it is told of it again (its backoff
        // shortened to 5 s, Download::addSources): here 2 s
        QSignalSpy found(b.p.get(), &NetworkPlugin::sourcesFound);
        std::unique_ptr<Client> again;
        connect(b.p.get(), &NetworkPlugin::sourcesFound, this, [&](const QString &id, const QList<SearchSource> &l) {
            if (l.size() != 1) return;
            QTimer::singleShot(2000, this, [&, id, src = l[0]] {
                again = std::make_unique<Client>(b.p->openSource(id, h, up.content.size(), src), up.content.size());
                again->s->open();
            });
        });
        QPointer<QuicConn> oc;
        up.n->reach(PeerAddr{b.p->node()->id(), b.p->node()->adopted(), {}}, [&](QuicConn *k) { oc = k; });
        QTRY_VERIFY_WITH_TIMEOUT(oc && oc->isReady(), 10000);
        up.conn = oc;
        const qsizetype asked = up.requests.size();
        QVERIFY(up.offer());
        // second audit, answer 4: the offer is answered at once with a FileRequest, before the source opens (2 s)
        QTRY_COMPARE_WITH_TIMEOUT(up.requests.size(), asked + 1, 1000);
        QCOMPARE(up.requests.last().root, up.root);
        QVERIFY(!again);
        QTRY_COMPARE_WITH_TIMEOUT(found.size(), 1, 5000);
        QCOMPARE(found[0][0].toString(), QString("d"));
        QCOMPARE(found[0][1].value<QList<SearchSource>>().size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(again && again->ready(), 10000);   // on the offer's exchange
        QVERIFY(up.errors.isEmpty());
        QCOMPARE(up.requests.last().root, up.root);
        // review of 446d319, 1: what the engine said when it let a source go decides. Banned (or removed by
        // the user): it will not be opened, NOT_FOUND at once
        const auto offerAnswer = [&] {
            up.errors.clear();
            const int before = int(found.size());
            if (!up.offer()) return -2;
            (void)QTest::qWaitFor([&] { return !up.errors.isEmpty(); }, 1500);
            return up.errors.isEmpty() ? (found.size() > before ? 0 : -1) : up.errors.first();
        };
        QObject::disconnect(b.p.get(), &NetworkPlugin::sourcesFound, this, nullptr);
        again->s->setCloseReason(RangeSource::closeBanned(), "removed by the user");
        again->s->close();
        again.reset();
        QCOMPARE(offerAnswer(), int(Err::NotFound));
        b.p->findSources("d", h, up.content.size(), "debian-test.iso");
        QCOMPARE(offerAnswer(), int(Err::NotFound));    // looking for sources again does not undo a ban
        // paused: NOT_FOUND until the download looks for sources again; then the offer waits for a source (0)
        Client paused(b.p->openSource("d", h, up.content.size(), up.source()), up.content.size());
        paused.s->open();
        QTRY_COMPARE_WITH_TIMEOUT(paused.s->state(), RangeSource::Queued, 10000);
        paused.s->setCloseReason(RangeSource::closePaused(), QString());
        paused.s->close();
        b.p->stopFindSources("d");
        QCOMPARE(offerAnswer(), int(Err::NotFound));
        b.p->findSources("d", h, up.content.size(), "debian-test.iso");
        QCOMPARE(offerAnswer(), 0);
        // a long queue left (Auto Enter Queue): NOT_FOUND until the engine opens that source again
        Client parked(b.p->openSource("d", h, up.content.size(), up.source()), up.content.size());
        parked.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(parked.s->state() == RangeSource::Queued || parked.ready(), 10000);   // or the offer's slot
        parked.s->setCloseReason(RangeSource::closeLeftQueue(), "Remote queue too long (40 > 20)");
        parked.s->close();
        QCOMPARE(offerAnswer(), int(Err::NotFound));
        b.p->findSources("d", h, up.content.size(), "debian-test.iso");
        QCOMPARE(offerAnswer(), int(Err::NotFound));
    }

    // second audit, answer 4: an answered offer no source takes waits 10 s, then its stream ends (the uploader
    // sees an answered offer and a closed stream, not a failed offer)
    void answeredOfferWaitsTenSeconds()
    {
        Node::setSecondForTests(100);                  // 10 s are 1 s
        FakeUp up(randomBytes(2 * int(kBlock)));
        User b;
        b.p->start();
        b.p->findSources("d", hashesOf(up.root), up.content.size(), "debian-test.iso");   // wanted, no source open
        QPointer<QuicConn> oc;
        up.n->reach(PeerAddr{b.p->node()->id(), b.p->node()->adopted(), {}}, [&](QuicConn *k) { oc = k; });
        QTRY_VERIFY_WITH_TIMEOUT(oc && oc->isReady(), 10000);
        up.conn = oc;
        QElapsedTimer t;
        t.start();
        QPointer<Exchange> x = up.offer();
        QVERIFY(x);
        QTRY_COMPARE_WITH_TIMEOUT(up.requests.size(), 1, 500);
        QTRY_VERIFY_WITH_TIMEOUT(!x || !x->stream() || x->stream()->atEnd(), 5000);
        QVERIFY2(t.elapsed() >= 900 && t.elapsed() < 1800, qPrintable(QString::number(t.elapsed())));
        QVERIFY(up.errors.isEmpty());
        Node::setSecondForTests(1000);
    }

    // review of fdcbe51, 4 and of 446d319, 4: a download that gave the uploader away with nothing to ask is Ready
    // while the next one holds the slot, so the engine can ask it for ranges; asked, it gets the uploader back
    // from a holder that has nothing to ask. Two downloads with nothing to ask never swap. The uploader counts
    // the peer's idle time over the switch (OctoMX's Uploads keep lastWant)
    void yieldedDownloadGetsTheTurnBack()
    {
        Node::setSecondForTests(100);                  // 5 s are 0.5 s
        User a, b;
        const QByteArray one = randomBytes(2 * int(kBlock)), two = randomBytes(2 * int(kBlock));
        a.p->setSharedFiles({a.lib.add("debian-one.iso", one), a.lib.add("debian-two.iso", two)});
        a.p->start();
        b.p->start();
        const QByteArray r1 = mx::hash::Blake3::hash(one), r2 = mx::hash::Blake3::hash(two);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + r1.toHex()))
                                 && QFile::exists(a.dir.filePath("ed3k/trees/" + r2.toHex())), 10000);
        Client c1(b.p->openSource("d1", hashesOf(r1), one.size(), sourceOf(a)), one.size());
        Client c2(b.p->openSource("d2", hashesOf(r2), two.size(), sourceOf(a)), two.size());
        auto *s1 = static_cast<Ed3kSource *>(c1.s.get());
        auto *s2 = static_cast<Ed3kSource *>(c2.s.get());
        c1.s->open();
        c2.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready() && s1->hasStream(), 10000);
        const QByteArray peer = b.p->node()->id();
        QTRY_VERIFY_WITH_TIMEOUT(a.p->uploads()->lastWantOf(peer) > 0, 5000);
        const qint64 wanted = a.p->uploads()->lastWantOf(peer);
        // the first had nothing to ask: the second, which never had its turn, gets the uploader
        QTRY_VERIFY_WITH_TIMEOUT(c2.ready() && s2->hasSlot(), 10000);
        QVERIFY(!s1->hasStream());
        QTRY_COMPARE_WITH_TIMEOUT(c1.s->state(), RangeSource::Ready, 2000);   // the engine may ask it
        // a switch of files asks for nothing: the idle time runs on, only the moments the slot was held between
        // the two streams do not count (12.5)
        QVERIFY2(a.p->uploads()->lastWantOf(peer) - wanted < 200, qPrintable(QString::number(a.p->uploads()->lastWantOf(peer) - wanted)));
        // neither asks anything: no swapping back and forth (5 s here are 50 s)
        const qsizetype states1 = c1.states.size(), states2 = c2.states.size();
        QTest::qWait(5000);
        QCOMPARE(c1.states.size(), states1);
        QCOMPARE(c2.states.size(), states2);
        QVERIFY(s2->hasStream());
        QVERIFY(!s1->hasStream());
        // the engine asks the first for ranges: it gets the uploader back and the file
        Fetcher f1(c1.s.get(), one.size());
        f1.ask();
        QTRY_VERIFY2_WITH_TIMEOUT(f1.done(), qPrintable(c1.s->stateText() + " | " + f1.faults.join(';') + " | " + c2.s->stateText()), 10000);
        QVERIFY(f1.got == one);
        QVERIFY(f1.faults.isEmpty());
        QVERIFY(!s2->hasStream());
        Node::setSecondForTests(1000);
    }

    // two downloads at one uploader, asked by an engine for the whole file, while the uploader sends a block
    // every `everyMs`; returns the two fetchers' longest wait for a first byte and how many ranges went back
    void takeTurns(int everyMs, qint64 *longest, int *returned)
    {
        FakeUp up(randomBytes(12 * int(kBlock)));
        up.hold = true;
        QTimer release;
        connect(&release, &QTimer::timeout, this, [&] { if (!up.held.isEmpty()) up.held.takeFirst()(); });
        release.start(everyMs);
        User b;
        b.p->start();
        const FileHashes h = hashesOf(up.root);
        Client c1(b.p->openSource("d1", h, up.content.size(), up.source()), up.content.size());
        Client c2(b.p->openSource("d2", h, up.content.size(), up.source()), up.content.size());
        auto *s1 = static_cast<Ed3kSource *>(c1.s.get());
        auto *s2 = static_cast<Ed3kSource *>(c2.s.get());
        c1.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready() && s1->hasStream(), 10000);
        c2.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c2.ready() && s2->hasSlot(), 10000);   // c1 had nothing to ask
        QTRY_COMPARE_WITH_TIMEOUT(c1.s->state(), RangeSource::Ready, 2000);
        // both asked; c2 holds the uploader and asks 2 blocks at a time once c1 waits with ranges
        QElapsedTimer t;
        t.start();
        Fetcher f1(c1.s.get(), up.content.size()), f2(c2.s.get(), up.content.size());
        f1.ask();
        f2.ask();
        QTRY_VERIFY_WITH_TIMEOUT(!up.held.isEmpty(), 2000);
        QVERIFY(up.held.size() <= 2);
        QTRY_VERIFY_WITH_TIMEOUT(s1->hasStream(), 10000);   // after 20 s (2 s here), when c2's asked blocks are in
        QVERIFY2(t.elapsed() >= 1500, qPrintable(QString::number(t.elapsed())));
        QVERIFY(!s2->hasStream());
        QTRY_VERIFY_WITH_TIMEOUT(f1.done() && f2.done(), 60000);
        QVERIFY(f1.got == up.content);
        QVERIFY(f2.got == up.content);
        QVERIFY2(f1.faults.isEmpty() && f2.faults.isEmpty(), qPrintable((f1.faults + f2.faults).join(';')));
        *longest = qMax(f1.longest, f2.longest);
        *returned = f1.returned + f2.returned;
    }

    // review of 446d319, 4 and of a1dbc26, 1: a download the engine asks for ranges while another download of
    // the same uploader keeps asking gets its turn after 20 s; the holder's ranges not done go back to the
    // engine as no fault. However slow the uploader, no request waits as long as the engine's timeout (60 s,
    // 3 of them close the source): a waiting one gives its requests back after 40 s and keeps its claim
    void busyDownloadsTakeTurns()
    {
        Node::setSecondForTests(100);                  // 20 s are 2 s, 40 s are 4 s, the engine's 60 s are 6 s
        qint64 longest = 0;
        int returned = 0;
        takeTurns(400, &longest, &returned);           // 0.4 s a block: c2's 2 blocks are in within the 4 s
        if (QTest::currentTestFailed()) return Node::setSecondForTests(1000);
        QVERIFY2(longest < 4500, qPrintable(QString::number(longest)));
        takeTurns(1800, &longest, &returned);          // 1.8 s a block (15 KiB/s and less, scaled)
        if (QTest::currentTestFailed()) return Node::setSecondForTests(1000);
        QVERIFY2(longest < 5000, qPrintable(QString::number(longest)));   // under the engine's 6 s
        QVERIFY(returned > 0);
        Node::setSecondForTests(1000);
    }

    // review of a1dbc26, 1: a download waiting for its turn is Ready only while the holder has a slot. Queued
    // or sent away for hours, the holder hands nothing over: the waiting one gives its requests back (no fault)
    // and waits, not Ready, so the engine asks it nothing that would time out
    void waitingFollowsTheHolderSlot()
    {
        Node::setSecondForTests(100);
        FakeUp up(randomBytes(4 * int(kBlock)));
        up.first = [&](Exchange *x, const FileRequestMsg &) {     // the second stream (c2's) is queued first
            if (up.streams.size() == 2) up.status(x, true, 2, 0);
            else up.grant(x, true);
        };
        User b;
        b.p->start();
        const FileHashes h = hashesOf(up.root);
        Client c1(b.p->openSource("d1", h, up.content.size(), up.source()), up.content.size());
        Client c2(b.p->openSource("d2", h, up.content.size(), up.source()), up.content.size());
        auto *s1 = static_cast<Ed3kSource *>(c1.s.get());
        auto *s2 = static_cast<Ed3kSource *>(c2.s.get());
        c1.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready(), 10000);
        c2.s->open();
        // c1 has nothing to ask and gives the uploader to c2, which is queued there: c1 is not Ready
        QTRY_COMPARE_WITH_TIMEOUT(c2.s->state(), RangeSource::Queued, 10000);
        QVERIFY(!s1->hasStream());
        QTest::qWait(500);
        QCOMPARE(c1.s->state(), RangeSource::Connecting);
        up.grant(up.streams.last(), true);
        QTRY_VERIFY_WITH_TIMEOUT(s2->hasSlot(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(c1.s->state(), RangeSource::Ready, 2000);
        up.hold = true;                                // c2 keeps asking, so it keeps the uploader
        Fetcher f1(c1.s.get(), up.content.size()), f2(c2.s.get(), up.content.size());
        f2.ask();
        f1.ask();
        QTRY_COMPARE_WITH_TIMEOUT(c1.s->state(), RangeSource::Busy, 2000);
        // the uploader queues c2: c1 gives its requests back and waits quietly
        QVERIFY(!up.streams.isEmpty() && up.streams.last());
        up.status(up.streams.last(), true, 3, 0);
        QTRY_VERIFY_WITH_TIMEOUT(c1.s->state() == RangeSource::Connecting && f1.returned == 1, 2000);
        QVERIFY(f1.faults.isEmpty());
        QTest::qWait(1000);
        QCOMPARE(c1.s->state(), RangeSource::Connecting);
        QCOMPARE(f1.returned, 1);                      // asked nothing since
        // a slot again: c1 may be asked
        up.grant(up.streams.last(), true);
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready(), 2000);
        // queued with a recheck of hours: the holder closes its stream and waits; so does c1
        up.status(up.streams.last(), true, 3, 7200);
        QTRY_COMPARE_WITH_TIMEOUT(c2.s->state(), RangeSource::Queued, 2000);
        QTRY_COMPARE_WITH_TIMEOUT(c1.s->state(), RangeSource::Connecting, 2000);
        QTest::qWait(1000);
        QCOMPARE(c1.s->state(), RangeSource::Connecting);
        QVERIFY2(f1.faults.isEmpty(), qPrintable(f1.faults.join(';')));
        for (const QString &e : std::as_const(f2.faults)) QCOMPARE(e, QString("Upload slot taken back"));   // the holder's own
        Node::setSecondForTests(1000);
    }

    // Bug 2: not used for 4 h after wrong data, also when the engine let the source go and after a restart
    void avoidedSourceIsRemembered()
    {
        User a, b;
        const QByteArray content = randomBytes(4 * int(kBlock));
        a.p->setSharedFiles({a.lib.add("ubuntu-test.iso", content)});
        a.p->start();
        b.p->start();
        const FileHashes h = hashesOf(mx::hash::Blake3::hash(content));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 10000);
        a.lib.damaged = true;                          // block 2 goes out damaged
        {
            Client c(b.p->openSource("d", h, content.size(), sourceOf(a)), content.size());
            c.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
            c.s->request(3 * kBlock, kBlock);          // the final block first: it proves the size (12.3)
            c.s->request(0, 3 * kBlock);
            QTRY_COMPARE_WITH_TIMEOUT(c.s->state(), RangeSource::Failed, 20000);
            QCOMPARE(c.s->stateText(), QString("Sent wrong data"));
        }
        QTest::qWait(1500);                            // the plugin forgets the values of a file nobody fetches
        const auto opened = [&]() -> QString {
            std::unique_ptr<RangeSource> s(b.p->openSource("d", h, content.size(), sourceOf(a)));
            s->open();
            for (int i = 0; i < 100 && s->state() != RangeSource::Failed; ++i) QTest::qWait(50);
            return s->stateText();
        };
        QCOMPARE(opened(), QString("Not used: it sent wrong data"));
        QVERIFY(!b.p->node()->banned(a.p->node()->id()));     // one bad block is no ban
        b.make();
        b.p->start();
        QCOMPARE(opened(), QString("Not used: it sent wrong data"));
        // told about the block, the uploader found its copy damaged and stopped sharing it; repaired, shared again
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 5000);
        a.lib.damaged = false;
        a.p->setSharedFiles({a.lib.add("ubuntu-test.iso", content)});
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 10000);
        SourceHub::s_clockShift = 4 * 3600 + 10;       // 4 h later it is a source again
        b.make();
        b.p->start();
        std::unique_ptr<RangeSource> s(b.p->openSource("d", h, content.size(), sourceOf(a)));
        s->open();
        QTRY_VERIFY_WITH_TIMEOUT(s->state() == RangeSource::Ready, 10000);
    }

    // Bug 3: a bad block before the size is proven drops the values; honest sources are not blamed, the sender and
    // the source of the values are not used for 4 h. The final block comes first (fourth fix round, 2) from one source
    // at a time (fifth fix round), so before the proof only that source's final block can be bad: here the liar
    // gives the values and a bad final block; the honest source waits, then fetches values and final block itself
    void badFirstBlockSparesHonestSources()
    {
        const QByteArray content = randomBytes(8 * int(kBlock));
        FakeUp liar(content), honest(content);
        liar.hold = honest.hold = true;
        liar.corrupt = 7;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(liar.root);
        Client cl(b.p->openSource("d", h, content.size(), liar.source()), content.size());
        Client ch(b.p->openSource("d", h, content.size(), honest.source()), content.size());
        for (Client *c : {&cl, &ch}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(cl.ready() && ch.ready(), 10000);
        cl.s->request(2 * kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(liar.hashRequests, 1, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(liar.held.size(), 1, 10000);
        ch.s->request(5 * kBlock, kBlock);
        QTest::qWait(500);
        QCOMPARE(honest.hashRequests, 0);              // waits for the proof
        QCOMPARE(honest.asked, QList<qint64>());
        liar.release();                                // the bad block: the size may be false
        QTRY_COMPARE_WITH_TIMEOUT(cl.s->state(), RangeSource::Failed, 10000);
        QVERIFY(b.p->hub()->avoided(liar.root, liar.n->id()));
        QVERIFY(!b.p->hub()->avoided(liar.root, honest.n->id()));
        QVERIFY(!b.p->node()->banned(liar.n->id()));
        QCOMPARE(liar.asked, QList<qint64>({7}));      // the final block first, not the block 2 the engine asked
        QVERIFY(liar.badBlocks.isEmpty());             // nobody is told before the size is proven
        honest.hold = false;
        honest.release();
        QTRY_COMPARE_WITH_TIMEOUT(ch.done, kBlock, 10000);   // its turn: values, the final block, then block 5
        QVERIFY(ch.got.mid(5 * kBlock, kBlock) == content.mid(5 * kBlock, kBlock));
        QCOMPARE(honest.hashRequests, 1);
        QCOMPARE(honest.asked, QList<qint64>({7, 5}));
        QVERIFY(ch.errors.isEmpty());
    }

    // fourth fix round, 2 (12.3): only the final block proves the size, so it and its values are fetched first,
    // before the blocks the engine asked. A hostile source that sends a corrupt block early (the first one the engine
    // asks) is then blamed alone: told by BadBlock, not used for 4 h; the values and their source stay
    void hostileEarlyBlockCountsAgainstItsSender()
    {
        const QByteArray content = randomBytes(8 * int(kBlock));
        FakeUp values(content), liar(content);
        liar.corrupt = 0;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(values.root);
        Client cl(b.p->openSource("d", h, content.size(), liar.source()), content.size());
        Client cv(b.p->openSource("d", h, content.size(), values.source()), content.size());
        for (Client *c : {&cl, &cv}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(cv.ready() && cl.ready(), 10000);
        cl.s->request(0, kBlock);                      // the engine's order: the first block first
        QTRY_COMPARE_WITH_TIMEOUT(cl.s->state(), RangeSource::Failed, 10000);
        QCOMPARE(cl.s->stateText(), QString("Sent wrong data"));
        QCOMPARE(liar.asked, QList<qint64>({7, 0}));   // the final block came first and proved the size
        QTRY_COMPARE_WITH_TIMEOUT(liar.badBlocks, QList<quint64>({0}), 5000);
        QVERIFY(b.p->hub()->avoided(values.root, liar.n->id()));
        QVERIFY(!b.p->hub()->avoided(values.root, values.n->id()));
        QVERIFY(!b.p->node()->banned(liar.n->id()));   // one bad block is no ban
        cv.s->request(0, kBlock);                      // the values held: the block from an honest source
        QTRY_COMPARE_WITH_TIMEOUT(cv.done, kBlock, 10000);
        QVERIFY(cv.got.left(kBlock) == content.left(kBlock));
        QCOMPARE(values.hashRequests, 0);
        QCOMPARE(values.asked, QList<qint64>({0}));    // the final block was not fetched again
    }

    // fifth fix round, R2 (12.3): a partial source without block n-1 that has its slot at once asks nothing until an
    // honest full source's final block proved the size, so its corrupt block 0 counts against it alone; the final
    // block kept for the engine is freed once the engine took it
    void partialSourceWaitsForTheProof()
    {
        const qint64 n = 20;                           // 5 MiB: two pieces of availability, the final block in the second
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp honest(content), liar(content);
        honest.hold = true;                            // its final block comes when the test says
        liar.have = QByteArray(1, char(0x01));         // the first piece only
        liar.corrupt = 0;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(honest.root);
        Client cl(b.p->openSource("d", h, content.size(), liar.source()), content.size());
        Client ch(b.p->openSource("d", h, content.size(), honest.source()), content.size());
        for (Client *c : {&cl, &ch}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(ch.ready() && cl.ready(), 10000);
        cl.s->request(0, kBlock);                      // the engine's order: the first block first, at the liar
        ch.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(honest.asked, QList<qint64>({n - 1}), 10000);
        QTest::qWait(1500);
        QCOMPARE(liar.asked, QList<qint64>());         // no block before the proof
        QCOMPARE(liar.hashRequests + honest.hashRequests, 1);   // the values from either: they are checked against the root
        QVERIFY(cl.s->state() != RangeSource::Failed);
        honest.release();
        honest.hold = false;
        QTRY_COMPARE_WITH_TIMEOUT(cl.s->state(), RangeSource::Failed, 10000);
        QCOMPARE(cl.s->stateText(), QString("Sent wrong data"));
        QCOMPARE(liar.asked, QList<qint64>({0}));
        QTRY_COMPARE_WITH_TIMEOUT(liar.badBlocks, QList<quint64>({0}), 5000);
        QVERIFY(b.p->hub()->avoided(honest.root, liar.n->id()));
        QVERIFY(!b.p->hub()->avoided(honest.root, honest.n->id()));
        QTRY_COMPARE_WITH_TIMEOUT(ch.done, kBlock, 10000);
        const auto f = b.p->valuesForTests(honest.root, content.size());
        QVERIFY(f && f->sizeProven && !f->lastBlock.isEmpty());
        ch.s->request((n - 1) * kBlock, kBlock);       // the engine takes the final block: from the cache, then freed
        QTRY_COMPARE_WITH_TIMEOUT(ch.done, 2 * kBlock, 10000);
        QVERIFY(ch.got.mid(int((n - 1) * kBlock)) == content.mid(int((n - 1) * kBlock)));
        QVERIFY(f->lastBlock.isEmpty());
        QCOMPARE(honest.asked.count(n - 1), 1);
    }

    // fifth fix round, second pass (12.3): only a source that can serve block n-1 now holds others back. Partial
    // sources only, or a full source that queues them (the reviewer's case: rank 3, connected): the partial source
    // with a slot is asked at once, and keeps its slot
    void noFullSource()
    {
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp p1(content), p2(content), full(content);
        p1.have = p2.have = QByteArray(1, char(0x01));
        p1.takeIdle = true;
        full.first = [&](Exchange *x, const FileRequestMsg &) { full.status(x, true, 3, 0); };
        User b;
        b.p->start();
        const FileHashes h = hashesOf(p1.root);
        Client cf(b.p->openSource("d", h, content.size(), full.source()), content.size());
        cf.s->open();
        QTRY_COMPARE_WITH_TIMEOUT(cf.s->state(), RangeSource::Queued, 10000);
        Client c1(b.p->openSource("d", h, content.size(), p1.source()), content.size());
        Client c2(b.p->openSource("d", h, content.size(), p2.source()), content.size());
        for (Client *c : {&c1, &c2}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready() && c2.ready(), 10000);
        QElapsedTimer t;
        t.start();
        c1.s->request(0, kBlock);
        c2.s->request(kBlock, kBlock);
        QTRY_VERIFY_WITH_TIMEOUT(c1.done == kBlock && c2.done == kBlock, 15000);
        QVERIFY2(t.elapsed() < 5000, qPrintable(QString::number(t.elapsed())));   // no wait (the bound is 20 s)
        QVERIFY(c1.got.left(kBlock) == content.left(kBlock));
        QCOMPARE(cf.s->state(), RangeSource::Queued);
        QCOMPARE(p1.slotsTaken, 0);
        QCOMPARE(full.asked, QList<qint64>());
    }

    // fifth fix round, second pass (12.3): a full source with a slot that never sends block n-1 (nor its values)
    // holds a partial source back 20 s at most, under the 30 s after which the uploader takes an idle slot away
    void hostileHolderHoldsBackAtMost20s()
    {
        Node::setSecondForTests(100);                  // 20 s are 2 s, 30 s 3 s
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp hostile(content), part(content);
        hostile.hold = true;                           // never sends a block
        hostile.hashMode = 1;                          // never answers a HashRequest
        part.have = QByteArray(1, char(0x01));
        part.takeIdle = true;                          // gives the values: the hostile one does not
        User b;
        b.p->start();
        const FileHashes h = hashesOf(part.root);
        Client ch(b.p->openSource("d", h, content.size(), hostile.source()), content.size());
        Client cp(b.p->openSource("d", h, content.size(), part.source()), content.size());
        for (Client *c : {&ch, &cp}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(ch.ready() && cp.ready(), 10000);
        ch.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(hostile.asked, QList<qint64>({n - 1}), 5000);
        QElapsedTimer t;
        t.start();
        cp.s->request(0, kBlock);
        QTest::qWait(1200);
        QCOMPARE(part.asked, QList<qint64>());         // held back
        QTRY_COMPARE_WITH_TIMEOUT(part.hashRequests, 1, 400);   // meanwhile the values, 10 s after the hostile one was asked
        QTRY_COMPARE_WITH_TIMEOUT(part.asked, QList<qint64>({0}), 3000);
        const qint64 at = t.elapsed();
        QVERIFY2(at >= 1800 && at < 2700, qPrintable(QString::number(at)));   // 20 s and a watch period
        QTest::qWait(800);                             // past the 30 s of the slot
        QCOMPARE(part.slotsTaken, 0);
        Node::setSecondForTests(1000);
    }

    // fifth fix round, second pass (12.3): a fetcher of block n-1 that did not bring it in 30 s holds nobody back
    // any more: a partial source that comes after it waits only until then, not 20 s
    void failedFetcherHoldsNothing()
    {
        Node::setSecondForTests(100);
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp hostile(content), part(content);
        hostile.hold = true;
        part.have = QByteArray(1, char(0x01));
        User b;
        b.p->start();
        const FileHashes h = hashesOf(part.root);
        Client ch(b.p->openSource("d", h, content.size(), hostile.source()), content.size());
        ch.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(ch.ready(), 10000);
        ch.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(hostile.asked, QList<qint64>({n - 1}), 5000);
        QElapsedTimer t;
        t.start();
        QTest::qWait(2400);                            // 24 s of its 30
        Client cp(b.p->openSource("d", h, content.size(), part.source()), content.size());
        cp.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(cp.ready(), 10000);
        const qint64 asked = t.elapsed();
        cp.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(part.asked, QList<qint64>({0}), 5000);
        QVERIFY2(t.elapsed() - asked < 1400, qPrintable(QString::number(t.elapsed() - asked)));   // not the 2 s
        QVERIFY(t.elapsed() >= 2900);                  // the 30 s ran out first
        Node::setSecondForTests(1000);
    }

    // fifth fix round, second pass (12.3): hostile full sources with slots that keep coming and going (the fetcher
    // of block n-1 changes each time) do not restart the 20 s: the bound is per download
    void hostileHoldersKeepAppearing()
    {
        // [small-612] 200 ms a protocol second (was 100): the frames and handshakes of the fetchers that come and go
        // take about the same time on any scale, and at 100 ms they made the 2 s window too narrow on a loaded Mac
        // (asked at 2641 ms of at most 2622: "the last change 793 ms before, timers up to 161 ms late")
        Node::setSecondForTests(200);
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp part(content);
        part.have = QByteArray(1, char(0x01));
        part.takeIdle = true;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(part.root);
        std::vector<std::unique_ptr<FakeUp>> ups;
        std::vector<std::unique_ptr<Client>> cs;
        const auto hostile = [&] {
            ups.push_back(std::make_unique<FakeUp>(content));
            ups.back()->hold = true;
            ups.back()->hashMode = 1;
            cs.push_back(std::make_unique<Client>(b.p->openSource("d", h, content.size(), ups.back()->source()), content.size()));
            cs.back()->s->open();
            if (!QTest::qWaitFor([&] { return cs.back()->ready(); }, 5000)) return false;
            cs.back()->s->request(kBlock, kBlock);
            return QTest::qWaitFor([&] { return ups.back()->asked.size() == 1 || cs.size() > 1; }, 5000);
        };
        QVERIFY(hostile());
        Client cp(b.p->openSource("d", h, content.size(), part.source()), content.size());
        cp.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(cp.ready(), 10000);
        // [ed3k-12] by the code's clock (Node::now()) and against the fetchers' changes, not by a bound of wall time: on
        // a slow machine a change takes longer, and the first check of the 20 s comes later by as much as the timers
        LoopLag lag;
        const qint64 start = Node::now(), wait = 20 * Node::second();
        cp.s->request(0, kBlock);
        QList<qint64> changes;                         // when another fetcher took the place of the one before
        while (part.asked.isEmpty() && Node::now() - start < 3 * wait) {
            QTest::qWait(300);
            QVERIFY(hostile());                        // a new one with a slot, then the old one goes
            cs.erase(cs.begin());
            changes << Node::now();
        }
        QCOMPARE(part.asked, QList<qint64>({0}));
        const qint64 asked = part.askedAt.first(), at = asked - start;
        qint64 last = -1;                              // the last change before the partial source was asked
        for (const qint64 c : std::as_const(changes))
            if (c < asked) last = c;
        const QString seen = QString("asked at %1 ms, the last change %2 ms before, timers up to %3 ms late")
                                 .arg(at).arg(last < 0 ? -1 : asked - last).arg(lag.most());
        QVERIFY2(at >= wait, qPrintable(seen));        // the 20 s from the download's first wait
        QVERIFY2(last >= 0, qPrintable(seen));         // fetchers came and went meanwhile
        QVERIFY2(asked - last < wait, qPrintable(seen));   // not counted again from a later fetcher
        // and not later than its check after the 20 s: a watch period (2 s) and the timers' measured lateness, for the
        // first wait and for the check (and 100 ms for the frames between the two nodes of this thread)
        QVERIFY2(at < wait + 2 * Node::second() + 2 * lag.most() + 100, qPrintable(seen));
        QCOMPARE(part.slotsTaken, 0);
        cs.clear();
        Node::setSecondForTests(1000);
    }

    // fifth fix round, second pass (12.3): a resumed download with block n-1 on disk and partial sources only:
    // the values from a partial source, and with them the disk copy, prove the size; nobody waits, also not for
    // a hostile full source with a slot
    void resumedWithPartialSources()
    {
        Node::setSecondForTests(100);
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        const auto disk = [&](qint64 off, qint64 len) { return off == (n - 1) * kBlock ? content.mid(int(off), int(len)) : QByteArray(); };
        for (const bool withHostile : {false, true}) {
            FakeUp hostile(content), part(content);
            hostile.hold = true;
            hostile.hashMode = 1;
            part.have = QByteArray(1, char(0x01));
            User b;
            b.p->start();
            const FileHashes h = hashesOf(part.root);
            Client ch(b.p->openSource("d", h, content.size(), hostile.source()), content.size());
            const auto f = b.p->valuesForTests(part.root, content.size());
            QVERIFY(f);
            f->fromDisk = disk;
            if (withHostile) {
                ch.s->open();
                QTRY_VERIFY_WITH_TIMEOUT(ch.ready(), 10000);
                ch.s->request(kBlock, kBlock);
                QTRY_COMPARE_WITH_TIMEOUT(hostile.hashRequests, 1, 5000);
            }
            Client cp(b.p->openSource("d", h, content.size(), part.source()), content.size());
            cp.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(cp.ready(), 10000);
            QElapsedTimer t;
            t.start();
            cp.s->request(0, kBlock);
            QTRY_COMPARE_WITH_TIMEOUT(cp.done, kBlock, 5000);
            QVERIFY2(t.elapsed() < 1500, qPrintable(QString::number(t.elapsed())));   // under the 2 s of the bound
            QVERIFY(f->sizeProven);
            QCOMPARE(part.hashRequests, 1);
            QCOMPARE(part.asked, QList<qint64>({0}));
            QVERIFY(!hostile.asked.contains(n - 1));   // nothing fetched for the proof
        }
        Node::setSecondForTests(1000);
    }

    // sixth fix round (12.3), the reviewer's E2: an honest full source slower than the 20 s wait still protects the
    // values it gave. The hostile partial source asked after the wait sends a corrupt block 0; it is held unchecked
    // until the honest final block proves the size, then counts against its sender alone
    void slowHonestFetcherProtectsTheValues()
    {
        Node::setSecondForTests(100);                  // 20 s are 2 s, 45 s 4.5 s
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp honest(content), liar(content);
        honest.hold = true;                            // its final block comes when the test says: a slow line
        liar.have = QByteArray(1, char(0x01));
        liar.corrupt = 0;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(honest.root);
        Client ch(b.p->openSource("d", h, content.size(), honest.source()), content.size());
        ch.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(ch.ready(), 10000);
        ch.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(honest.asked, QList<qint64>({n - 1}), 5000);
        Client cl(b.p->openSource("d", h, content.size(), liar.source()), content.size());
        cl.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(cl.ready(), 10000);
        QElapsedTimer t;
        t.start();
        cl.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(liar.asked, QList<qint64>({0}), 4000);
        QVERIFY2(t.elapsed() >= 1800, qPrintable(QString::number(t.elapsed())));   // after the 20 s
        QTest::qWait(500);                             // its block is in, held
        QVERIFY(cl.s->state() != RangeSource::Failed);
        QVERIFY(liar.badBlocks.isEmpty());
        QVERIFY(!b.p->hub()->avoided(honest.root, honest.n->id()));
        QCOMPARE(cl.done, qint64(0));
        honest.hold = false;
        honest.release();
        QTRY_COMPARE_WITH_TIMEOUT(cl.s->state(), RangeSource::Failed, 3000);
        QCOMPARE(cl.s->stateText(), QString("Sent wrong data"));
        QTRY_COMPARE_WITH_TIMEOUT(liar.badBlocks, QList<quint64>({0}), 3000);   // told: the size was proven
        QVERIFY(b.p->hub()->avoided(honest.root, liar.n->id()));
        QVERIFY(!b.p->hub()->avoided(honest.root, honest.n->id()));
        QTRY_COMPARE_WITH_TIMEOUT(ch.done, kBlock, 5000);
        Node::setSecondForTests(1000);
    }

    // sixth fix round (12.3): hostile full sources with slots that never send block n-1 hold the blocks of an honest
    // partial source unchecked 45 s from the first wait at most, then they are checked under the tentative size;
    // when no source can serve block n-1 any more, at once
    void hostileHoldersNeverSend()
    {
        Node::setSecondForTests(100);
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        for (const bool leave : {false, true}) {
            FakeUp h1(content), h2(content), part(content);
            h1.hold = h2.hold = true;
            h1.hashMode = h2.hashMode = 1;
            part.have = QByteArray(1, char(0x01));
            part.takeIdle = true;
            User b;
            b.p->start();
            const FileHashes h = hashesOf(part.root);
            auto c1 = std::make_unique<Client>(b.p->openSource("d", h, content.size(), h1.source()), content.size());
            auto c2 = std::make_unique<Client>(b.p->openSource("d", h, content.size(), h2.source()), content.size());
            for (Client *c : {c1.get(), c2.get()}) c->s->open();
            QTRY_VERIFY_WITH_TIMEOUT(c1->ready() && c2->ready(), 10000);
            c1->s->request(kBlock, kBlock);
            c2->s->request(2 * kBlock, kBlock);
            QTRY_COMPARE_WITH_TIMEOUT(h1.asked.size() + h2.asked.size(), 1, 5000);   // one fetches block n-1
            Client cp(b.p->openSource("d", h, content.size(), part.source()), content.size());
            cp.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(cp.ready(), 10000);
            QElapsedTimer t;
            t.start();
            cp.s->request(0, 4 * kBlock);
            QTRY_VERIFY_WITH_TIMEOUT(!part.asked.isEmpty(), 4000);
            QTest::qWait(500);
            QCOMPARE(cp.done, qint64(0));              // held unchecked
            if (leave) {
                c1.reset();                            // nobody can serve block n-1 any more: checked at once
                c2.reset();
            }
            QTRY_COMPARE_WITH_TIMEOUT(cp.done, 4 * kBlock, 8000);
            const qint64 at = t.elapsed();
            if (leave) QVERIFY2(at < 3600, qPrintable(QString::number(at)));
            else QVERIFY2(at >= 4000 && at < 5600, qPrintable(QString::number(at)));   // the 45 s
            QVERIFY(cp.got.left(4 * kBlock) == content.left(4 * kBlock));
            QCOMPARE(part.slotsTaken, 0);
            QVERIFY(!b.p->hub()->avoided(part.root, part.n->id()));
        }
        Node::setSecondForTests(1000);
    }

    // sixth fix round (12.3): blocks held unchecked for the proof are 16 per download at most (asked ones counted),
    // shared by the sources with a slot, each keeping at least one so that its slot is not taken away
    void heldBlocksBounded()
    {
        Node::setSecondForTests(100);
        const qint64 n = 40;                           // 10 MiB: three pieces, block n-1 in the third
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp h1(content), h2(content), p1(content), p2(content);
        h1.hold = h2.hold = true;
        h1.hashMode = h2.hashMode = 1;
        p1.have = QByteArray(1, char(0x01));
        p2.have = QByteArray(1, char(0x02));
        p1.takeIdle = p2.takeIdle = true;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(p1.root);
        Client c1(b.p->openSource("d", h, content.size(), h1.source()), content.size());
        Client c2(b.p->openSource("d", h, content.size(), h2.source()), content.size());
        for (Client *c : {&c1, &c2}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready() && c2.ready(), 10000);
        c1.s->request(32 * kBlock, kBlock);
        c2.s->request(33 * kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(h1.asked.size() + h2.asked.size(), 1, 5000);
        Client d1(b.p->openSource("d", h, content.size(), p1.source()), content.size());
        Client d2(b.p->openSource("d", h, content.size(), p2.source()), content.size());
        for (Client *c : {&d1, &d2}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(d1.ready() && d2.ready(), 10000);
        QElapsedTimer t;
        t.start();
        d1.s->request(0, 16 * kBlock);
        d2.s->request(16 * kBlock, 16 * kBlock);
        qsizetype most = 0;
        while (t.elapsed() < 4000) {
            QTest::qWait(50);
            most = qMax(most, p1.asked.size() + p2.asked.size());
        }
        // seventh fix round: one budget of 16, and one more for a source that holds none; third audit, M1: and one
        // block for a source with nothing outstanding for 10 s, at most 3 a source before the 45 s: 16 + 3 x 2
        QVERIFY2(most >= 2 && most <= 16 + 3 * 2, qPrintable(QString::number(most)));
        QVERIFY(!p1.asked.isEmpty() && !p2.asked.isEmpty());   // each its share
        QCOMPARE(d1.done + d2.done, qint64(0));
        QTRY_VERIFY_WITH_TIMEOUT(d1.done == 16 * kBlock && d2.done == 16 * kBlock, 15000);
        QCOMPARE(p1.slotsTaken + p2.slotsTaken, 0);
        Node::setSecondForTests(1000);
    }

    // seventh fix round (12.3), the reviewer's three runs: an honest full source fetching block n-1 holds it back
    // (a slow line) and a partial source sends a corrupt block 0 after the 20 s. Released at 25 s or at 33 s: the
    // fetcher is failed at 30 s but its block is still in flight, so the hold goes on, the size is proven and only the
    // liar is blamed. Never released: the hold ends at 45 s and the text's rule applies (no proof: the liar and the
    // source of the values are not used for 4 h)
    void slowFetcherHoldsTo45s_data()
    {
        QTest::addColumn<int>("releaseAt");
        QTest::newRow("25 s") << 2500;
        QTest::newRow("33 s") << 3300;
        QTest::newRow("never") << -1;
    }
    void slowFetcherHoldsTo45s()
    {
        QFETCH(int, releaseAt);
        Node::setSecondForTests(100);
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp honest(content), liar(content);
        honest.hold = true;
        liar.have = QByteArray(1, char(0x01));
        liar.corrupt = 0;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(honest.root);
        Client ch(b.p->openSource("d", h, content.size(), honest.source()), content.size());
        Client cl(b.p->openSource("d", h, content.size(), liar.source()), content.size());
        for (Client *c : {&ch, &cl}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(ch.ready() && cl.ready(), 10000);
        ch.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(honest.asked, QList<qint64>({n - 1}), 5000);
        QElapsedTimer t;
        t.start();
        cl.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(liar.asked, QList<qint64>({0}), 4000);
        if (releaseAt > 0) {
            while (t.elapsed() < releaseAt) QTest::qWait(20);
            QVERIFY(cl.s->state() != RangeSource::Failed);     // still held
            honest.hold = false;
            honest.release();
            QTRY_COMPARE_WITH_TIMEOUT(cl.s->state(), RangeSource::Failed, 3000);
            QTRY_COMPARE_WITH_TIMEOUT(liar.badBlocks, QList<quint64>({0}), 3000);
            QVERIFY(!b.p->hub()->avoided(honest.root, honest.n->id()));
            QVERIFY(b.p->valuesForTests(honest.root, content.size())->sizeProven);
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(cl.s->state(), RangeSource::Failed, 6000);
            QVERIFY2(t.elapsed() >= 4000, qPrintable(QString::number(t.elapsed())));   // the 45 s
            QVERIFY(liar.badBlocks.isEmpty());         // not proven: nobody told
            QVERIFY(b.p->hub()->avoided(honest.root, honest.n->id()));
        }
        QVERIFY(b.p->hub()->avoided(honest.root, liar.n->id()));
        Node::setSecondForTests(1000);
    }

    // seventh fix round (12.3): a fetcher that trickles block n-1 too slowly to finish within 60 s of the request is
    // failed at 30 s and another full source fetches it; one on course (here done at 40 s) keeps fetching it. Either
    // way the size is proven and the liar alone is blamed
    void tricklingFetcher_data()
    {
        QTest::addColumn<int>("secs");
        QTest::newRow("off course, 120 s") << 120;
        QTest::newRow("on course, 40 s") << 40;
    }
    void tricklingFetcher()
    {
        QFETCH(int, secs);
        Node::setSecondForTests(100);
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp slow(content), other(content), liar(content);
        slow.trickleBlock = n - 1;
        slow.trickleSecs = secs;                       // 256 KiB over 120 s: 2,185 B/s, under the course of 60 s
        liar.have = QByteArray(1, char(0x01));
        liar.corrupt = 0;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(slow.root);
        Client cs(b.p->openSource("d", h, content.size(), slow.source()), content.size());
        cs.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(cs.ready(), 10000);
        cs.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(slow.asked, QList<qint64>({n - 1}), 5000);
        // [ed3k-12] the trickle is sent by the clock (FakeUp), and the time of the change is taken by the code's clock
        // from when block n-1 was asked of the slow one, bounded by the 30 s plus a watch period (2 s) and the timers'
        // measured lateness
        LoopLag lag;
        Client co(b.p->openSource("d", h, content.size(), other.source()), content.size());
        Client cl(b.p->openSource("d", h, content.size(), liar.source()), content.size());
        for (Client *c : {&co, &cl}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(co.ready() && cl.ready(), 10000);
        const qint64 ready = Node::now();
        co.s->request(2 * kBlock, kBlock);
        cl.s->request(0, kBlock);
        if (secs > 60) {
            QTRY_VERIFY_WITH_TIMEOUT(other.asked.contains(n - 1), 15000);
            const qint64 at = other.askedAt[other.asked.indexOf(n - 1)] - slow.askedAt.first(), due = 30 * Node::second();
            const QString seen = QString("at %1 ms, the others ready at %2 ms, timers up to %3 ms late")
                                     .arg(at).arg(ready - slow.askedAt.first()).arg(lag.most());
            QVERIFY2(at >= due - 2 * Node::second(), qPrintable(seen));   // at 30 s (less the frames on their way)
            QVERIFY2(at < qMax(due, ready - slow.askedAt.first()) + 2 * Node::second() + 2 * lag.most() + 100, qPrintable(seen));
        }
        QTRY_COMPARE_WITH_TIMEOUT(cl.s->state(), RangeSource::Failed, 5000);
        if (secs <= 60) QVERIFY(!other.asked.contains(n - 1));   // the role kept past 30 s
        QTRY_COMPARE_WITH_TIMEOUT(liar.badBlocks, QList<quint64>({0}), 3000);
        QVERIFY(!b.p->hub()->avoided(slow.root, slow.n->id()));
        QVERIFY(!b.p->hub()->avoided(slow.root, other.n->id()));
        Node::setSecondForTests(1000);
    }

    // seventh fix round, Low 1 (12.3): one budget of 16 held blocks for the download. A partial source takes all 16
    // after the 20 s; seven more get their slots one by one and take one block each (so their slots are kept), not a
    // share each: at most 16 + 7
    void heldBudgetSourcesOneByOne()
    {
        Node::setSecondForTests(200);                  // 20 s are 4 s, 45 s 9 s
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp hostile(content);
        hostile.hold = true;
        hostile.hashMode = 1;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(hostile.root);
        Client chost(b.p->openSource("d", h, content.size(), hostile.source()), content.size());
        chost.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(chost.ready(), 10000);
        chost.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(hostile.asked, QList<qint64>({n - 1}), 5000);
        std::vector<std::unique_ptr<FakeUp>> ups;
        std::vector<std::unique_ptr<Client>> cs;
        const auto part = [&] {
            ups.push_back(std::make_unique<FakeUp>(content));
            ups.back()->have = QByteArray(1, char(0x01));
            ups.back()->takeIdle = true;
            cs.push_back(std::make_unique<Client>(b.p->openSource("d", h, content.size(), ups.back()->source()), content.size()));
            cs.back()->s->open();
            if (!QTest::qWaitFor([&] { return cs.back()->ready(); }, 5000)) return false;
            cs.back()->s->request(0, 16 * kBlock);
            return true;
        };
        QVERIFY(part());
        const qint64 start = Node::now();
        QTRY_COMPARE_WITH_TIMEOUT(ups[0]->asked.size(), 16, 15000);  // all 16 after the 20 s
        // [ed3k-12] the seven come at one instant of the code's clock (Node::now() stands still until they are in):
        // inside the 45 s and before any of them is idle 10 s, however long a slow machine takes to open them
        std::optional<Node::Frozen> instant(std::in_place);
        QVERIFY2(Node::now() - start < 45 * Node::second(), qPrintable(QString::number(Node::now() - start)));
        for (int i = 1; i < 8; ++i) {
            QTest::qWait(20);
            QVERIFY(part());
        }
        for (int i = 1; i < 8; ++i) QTRY_VERIFY_WITH_TIMEOUT(!ups[i]->asked.isEmpty(), 10000);
        QTest::qWait(int(4 * Node::second()));        // two watch periods for a block too many
        qsizetype all = 0;
        for (int i = 0; i < 8; ++i) {
            if (i > 0) QCOMPARE(ups[i]->asked.size(), 1);      // one each, beyond the budget
            all += ups[i]->asked.size();
        }
        QCOMPARE(all, qsizetype(16 + 7));
        for (int i = 0; i < 8; ++i) QCOMPARE(cs[i]->done, qint64(0));   // held
        instant.reset();
        for (int i = 0; i < 8; ++i) QTRY_VERIFY_WITH_TIMEOUT(cs[i]->done == 16 * kBlock, 15000);
        for (int i = 0; i < 8; ++i) QCOMPARE(ups[i]->slotsTaken, 0);
        cs.clear();
        Node::setSecondForTests(1000);
    }

    // seventh fix round, Low 2: blocks held unchecked go when the source's stream ends (its slot taken back, sent
    // away until later): its ranges went back to the engine, and the budget is free again
    void heldBlocksLeaveWithTheStream()
    {
        Node::setSecondForTests(100);
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp hostile(content), part(content);
        hostile.hold = true;
        hostile.hashMode = 1;
        part.have = QByteArray(1, char(0x01));
        User b;
        b.p->start();
        const FileHashes h = hashesOf(part.root);
        Client chost(b.p->openSource("d", h, content.size(), hostile.source()), content.size());
        Client cp(b.p->openSource("d", h, content.size(), part.source()), content.size());
        for (Client *c : {&chost, &cp}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(chost.ready() && cp.ready(), 10000);
        chost.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(hostile.asked, QList<qint64>({n - 1}), 5000);
        cp.s->request(0, 4 * kBlock);
        auto *src = static_cast<Ed3kSource *>(cp.s.get());
        QTRY_COMPARE_WITH_TIMEOUT(src->heldForTests(), 4, 4000);
        part.status(part.streams.last(), false, 2, 1800);       // sent away for 1,800 s
        QTRY_COMPARE_WITH_TIMEOUT(cp.s->state(), RangeSource::Queued, 3000);
        QCOMPARE(src->heldForTests(), 0);
        QCOMPARE(cp.done, qint64(0));
        Node::setSecondForTests(1000);
    }

    // third audit, L1 (12.3): over one part of values (here 4 blocks), block n-1 on disk, and no source that can give
    // the final part's values (both NOT_FOUND, as packmule partial sources of files over 8 GiB), or one that never
    // answers: the other parts are fetched anyway, at once in the first case, after 30 s in the second, under the
    // tentative size; no source is given up for "No hash values"
    void finalPartValuesNowhere_data()
    {
        QTest::addColumn<bool>("silent");
        QTest::newRow("NOT_FOUND from all") << false;
        QTest::newRow("one never answers") << true;
    }
    void finalPartValuesNowhere()
    {
        QFETCH(bool, silent);
        Node::setSecondForTests(100);
        Ed3kSource::setPartBlocksForTests(4);
        const qint64 n = 12;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp u1(content), u2(content);
        u1.hashMissingFrom = u2.hashMissingFrom = 8;
        if (silent) u1.hashMode = 1;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(u1.root);
        Client c1(b.p->openSource("d", h, content.size(), u1.source()), content.size());
        Client c2(b.p->openSource("d", h, content.size(), u2.source()), content.size());
        const auto f = b.p->valuesForTests(u1.root, content.size());
        f->fromDisk = [&](qint64 off, qint64 len) { return off == (n - 1) * kBlock ? content.mid(int(off), int(len)) : QByteArray(); };
        for (Client *c : {&c1, &c2}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready() && c2.ready(), 10000);
        QElapsedTimer t;
        t.start();
        c1.s->request(0, kBlock);
        c2.s->request(4 * kBlock, kBlock);
        QTRY_VERIFY_WITH_TIMEOUT(c2.done == kBlock, 8000);
        if (silent) QVERIFY2(t.elapsed() >= 2800, qPrintable(QString::number(t.elapsed())));
        else QVERIFY2(t.elapsed() < 2500, qPrintable(QString::number(t.elapsed())));
        QVERIFY(c2.s->state() != RangeSource::Failed);
        QVERIFY(!f->sizeProven);                        // the tentative size: nobody gave the final part's values
    }

    // our reviewer, after e2aded2: when the size is proven, the blocks other sources hold are checked at once. A
    // partial liar holding a bad block 0 that is sent away right after the proof (before the next watch, which
    // would have checked it) is still told and not used
    void heldBlocksJudgedAtTheProof()
    {
        Node::setSecondForTests(100);
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp honest(content), liar(content);
        honest.hold = true;
        liar.have = QByteArray(1, char(0x01));
        liar.corrupt = 0;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(honest.root);
        Client ch(b.p->openSource("d", h, content.size(), honest.source()), content.size());
        Client cl(b.p->openSource("d", h, content.size(), liar.source()), content.size());
        for (Client *c : {&ch, &cl}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(ch.ready() && cl.ready(), 10000);
        ch.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(honest.asked, QList<qint64>({n - 1}), 5000);
        cl.s->request(0, kBlock);
        auto *src = static_cast<Ed3kSource *>(cl.s.get());
        QTRY_COMPARE_WITH_TIMEOUT(src->heldForTests(), 1, 4000);   // after the 20 s
        const auto f = b.p->valuesForTests(honest.root, content.size());
        honest.hold = false;
        honest.release();
        QElapsedTimer t;
        t.start();
        while (!f->sizeProven && t.elapsed() < 3000) QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        QVERIFY(f->sizeProven);
        liar.status(liar.streams.last(), false, 2, 1800);  // sent away: the stream ends
        QTRY_COMPARE_WITH_TIMEOUT(cl.s->state(), RangeSource::Failed, 3000);
        QVERIFY(b.p->hub()->avoided(honest.root, liar.n->id()));
        QTRY_COMPARE_WITH_TIMEOUT(liar.badBlocks, QList<quint64>({0}), 3000);
    }

    // [small-611] a block that fails its check is said in the log of the ed3k category: offset, length, whether it
    // came compressed (also when it was held unchecked and judged later, at the proof), whose values it was checked
    // against, whether the size was proven. Held block 0 of a partial liar, as heldBlocksJudgedAtTheProof; its
    // block comes compressed or raw
    void failedBlockIsLogged_data()
    {
        QTest::addColumn<bool>("compressed");
        QTest::newRow("raw") << false;
        QTest::newRow("compressed") << true;
    }
    void failedBlockIsLogged()
    {
        QFETCH(bool, compressed);
        static QStringList lines;
        lines.clear();
        static QtMessageHandler before = nullptr;
        before = qInstallMessageHandler([](QtMsgType t, const QMessageLogContext &c, const QString &m) {
            if (QByteArray(c.category ? c.category : "") == "mx.ed3k") lines << m;
            if (before) before(t, c, m);
        });
        const auto restore = qScopeGuard([] { qInstallMessageHandler(before); });
        Node::setSecondForTests(100);
        const qint64 n = 20;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp honest(content), liar(content);
        honest.hold = true;
        liar.have = QByteArray(1, char(0x01));
        if (compressed) liar.compress = true;          // random bytes as a frame of one repeated byte: wrong
        else liar.corrupt = 0;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(honest.root);
        Client ch(b.p->openSource("d", h, content.size(), honest.source()), content.size());
        Client cl(b.p->openSource("d", h, content.size(), liar.source()), content.size());
        for (Client *c : {&ch, &cl}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(ch.ready() && cl.ready(), 10000);
        ch.s->request(kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(honest.asked, QList<qint64>({n - 1}), 5000);
        cl.s->request(0, kBlock);
        auto *src = static_cast<Ed3kSource *>(cl.s.get());
        QTRY_COMPARE_WITH_TIMEOUT(src->heldForTests(), 1, 4000);
        QVERIFY(lines.isEmpty());                      // held unchecked: nothing said yet
        honest.hold = false;
        honest.release();
        QTRY_COMPARE_WITH_TIMEOUT(cl.s->state(), RangeSource::Failed, 5000);
        QCOMPARE(lines.size(), 1);
        const QString whose = liar.hashRequests > 0 ? "this source" : "another source";
        QCOMPARE(lines[0], QString("a block failed its check: offset 0 length %1 (came %2), values of %3, size proven")
                               .arg(kBlock).arg(compressed ? "compressed" : "raw", whose));
        Node::setSecondForTests(1000);
    }

    // [small-611] whose values the file holds for a block: a later answer takes over the blocks it covers, also
    // inside a range of another node and over several ranges
    void valuesOfABlock()
    {
        FileValues f;
        const QByteArray a("A"), b("B"), c("C");
        f.noteValues(0, 8, a);
        f.noteValues(2, 2, b);                         // inside A
        QCOMPARE(f.valuesOf(0), a);
        QCOMPARE(f.valuesOf(2), b);
        QCOMPARE(f.valuesOf(3), b);
        QCOMPARE(f.valuesOf(4), a);
        QCOMPARE(f.valuesOf(7), a);
        QCOMPARE(f.valuesOf(8), QByteArray());
        f.noteValues(3, 4, c);                         // over the end of B and into A
        QCOMPARE(f.valuesOf(2), b);
        QCOMPARE(f.valuesOf(3), c);
        QCOMPARE(f.valuesOf(6), c);
        QCOMPARE(f.valuesOf(7), a);
        f.noteValues(0, 10, b);                        // over all of them
        for (int i = 0; i < 10; ++i) QCOMPARE(f.valuesOf(i), b);
        QCOMPARE(f.cvFrom.size(), 1);
        QCOMPARE(f.valuesOf(10), QByteArray());
        f.noteValues(20, 4, c);                        // apart: the gap is nobody's
        QCOMPARE(f.valuesOf(15), QByteArray());
        QCOMPARE(f.valuesOf(21), c);
    }

    // seventh fix round, Low 3 (12.3): over one part of hash values (here 4 blocks instead of 4,096), with block n-1
    // on disk, no block of another part and none of its values are asked before the final part's values are in
    void finalPartFirst()
    {
        Ed3kSource::setPartBlocksForTests(4);
        const qint64 n = 12;                           // parts 0, 4, 8; block n-1 in part 8
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp u1(content), u2(content);
        u1.hashMode = 3;                               // its answers come after 600 ms
        u1.hashDelay = 600;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(u1.root);
        Client c1(b.p->openSource("d", h, content.size(), u1.source()), content.size());
        Client c2(b.p->openSource("d", h, content.size(), u2.source()), content.size());
        const auto f = b.p->valuesForTests(u1.root, content.size());
        QVERIFY(f);
        f->fromDisk = [&](qint64 off, qint64 len) { return off == (n - 1) * kBlock ? content.mid(int(off), int(len)) : QByteArray(); };
        for (Client *c : {&c1, &c2}) c->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready() && c2.ready(), 10000);
        c1.s->request(4 * kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(u1.hashFirsts, QList<quint64>({8}), 3000);   // the final part's values first
        c2.s->request(0, kBlock);
        QTest::qWait(400);                             // the answer not in yet
        QCOMPARE(u2.hashFirsts, QList<quint64>());    // no values of part 0
        QCOMPARE(u2.asked, QList<qint64>());          // no block of part 0
        QCOMPARE(u1.asked, QList<qint64>());
        QTRY_VERIFY_WITH_TIMEOUT(c1.done == kBlock && c2.done == kBlock, 10000);
        QVERIFY(f->sizeProven);
        QCOMPARE(u2.hashFirsts, QList<quint64>({0}));
        Ed3kSource::setPartBlocksForTests(4096);
    }

    // sixth fix round, L1 (12.3): the fetcher of block n-1 that loses its slot, or is sent away to come back later,
    // is no longer waited for: another source fetches block n-1 at once, not after 30 s
    void fetcherLosesItsSlot()
    {
        const qint64 n = 8;
        const QByteArray content = randomBytes(int(n * kBlock));
        for (const quint32 recheck : {0u, 1800u}) {
            FakeUp a(content), c(content);
            a.hold = true;
            User b;
            b.p->start();
            const FileHashes h = hashesOf(a.root);
            Client ca(b.p->openSource("d", h, content.size(), a.source()), content.size());
            ca.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(ca.ready(), 10000);
            ca.s->request(0, kBlock);
            QTRY_COMPARE_WITH_TIMEOUT(a.asked, QList<qint64>({n - 1}), 10000);
            Client cc(b.p->openSource("d", h, content.size(), c.source()), content.size());
            cc.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(cc.ready(), 10000);
            cc.s->request(kBlock, kBlock);
            QTest::qWait(500);
            QCOMPARE(c.asked, QList<qint64>());        // waits for the fetcher
            a.status(a.streams.last(), false, 2, recheck);   // its slot taken back (and sent away until later)
            QTRY_COMPARE_WITH_TIMEOUT(ca.s->state(), RangeSource::Queued, 5000);
            QTRY_COMPARE_WITH_TIMEOUT(cc.done, kBlock, 6000);
            QCOMPARE(c.asked, QList<qint64>({n - 1, 1}));
        }
    }

    // fifth fix round (12.3): one source fetches block n-1 and its values; another waits for the proof
    void oneSourceFetchesTheFinalBlock()
    {
        const qint64 n = 8;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp a(content), c(content);
        a.hold = true;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(a.root);
        Client ca(b.p->openSource("d", h, content.size(), a.source()), content.size());
        ca.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(ca.ready(), 10000);
        ca.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(a.asked, QList<qint64>({n - 1}), 10000);
        Client cc(b.p->openSource("d", h, content.size(), c.source()), content.size());
        cc.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(cc.ready(), 10000);
        cc.s->request(kBlock, kBlock);
        QTest::qWait(1500);
        QCOMPARE(c.asked, QList<qint64>());
        QCOMPARE(c.hashRequests, 0);
        a.release();
        a.hold = false;
        QTRY_VERIFY_WITH_TIMEOUT(ca.done == kBlock && cc.done == kBlock, 10000);
        QCOMPARE(a.asked.count(n - 1) + c.asked.count(n - 1), 1);
    }

    // fifth fix round (12.3): a resumed download whose final block is on disk, verified: its values prove the size,
    // the block is not fetched again
    void finalBlockOnDisk()
    {
        const qint64 n = 8;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp up(content);
        User b;
        b.p->start();
        const FileHashes h = hashesOf(up.root);
        Client c(b.p->openSource("d", h, content.size(), up.source()), content.size());
        const auto f = b.p->valuesForTests(up.root, content.size());
        QVERIFY(f);
        f->fromDisk = [&](qint64 off, qint64 len) { return off == (n - 1) * kBlock ? content.mid(int(off), int(len)) : QByteArray(); };
        c.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
        c.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(c.done, kBlock, 10000);
        QVERIFY(f->sizeProven);
        QCOMPARE(up.asked, QList<qint64>({0}));
        QCOMPARE(up.hashRequests, 1);
    }

    // 12.3: a block may come compressed; one of the wrong length or with a dictionary is a protocol fault
    void compressedBlocks()
    {
        QByteArray content;
        for (char c : {'a', 'b', 'c', 'd'}) content += QByteArray(int(kBlock), c);
        content += QByteArray(1000, 'e');
        FakeUp up(content);
        up.compress = true;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(up.root);
        {
            Client c(b.p->openSource("d", h, content.size(), up.source()), content.size());
            c.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
            c.s->request(0, content.size());
            QTRY_COMPARE_WITH_TIMEOUT(c.done, qint64(content.size()), 10000);
            QVERIFY(c.got == content);
            QVERIFY(!up.raws.isEmpty() && !up.raws.contains(true));   // compression is not refused
        }
        for (int bad : {0, 1}) {
            FakeUp liar(content);
            liar.compress = true;
            (bad ? liar.dictionary : liar.wrongPlain) = 2;
            Client c(b.p->openSource("d", h, content.size(), liar.source()), content.size());
            c.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
            c.s->request(2 * kBlock, kBlock);
            QTRY_COMPARE_WITH_TIMEOUT(c.s->state(), RangeSource::Failed, 10000);
            QCOMPARE(c.s->stateText(), QString("Protocol error"));
            QVERIFY(b.p->hub()->avoided(up.root, liar.n->id()));   // 4 h, no ban
            QVERIFY(!b.p->node()->banned(liar.n->id()));
        }
    }

    // 12: below 20 KiB/s of upload limit, at most 3, 4 or 5 times that down, without a download limit too
    void ratioRule()
    {
        QCOMPARE(SourceHub::ratioLimit(0), qint64(0));
        QCOMPARE(SourceHub::ratioLimit(20 * 1024), qint64(0));
        QCOMPARE(SourceHub::ratioLimit(3 * 1024), qint64(9 * 1024));
        QCOMPARE(SourceHub::ratioLimit(4 * 1024), qint64(16 * 1024));
        QCOMPARE(SourceHub::ratioLimit(10 * 1024), qint64(50 * 1024));
        Limits l;
        l.up = 16 * 1024;                              // 80 KiB/s down at most
        User a, b;
        b.limiter = &l;
        b.make();
        const QByteArray content = randomBytes(2 * int(kBlock));
        a.p->setSharedFiles({a.lib.add("debian-test.iso", content)});
        a.p->start();
        b.p->start();
        const FileHashes h = hashesOf(mx::hash::Blake3::hash(content));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 10000);
        Client c(b.p->openSource("d", h, content.size(), sourceOf(a)), content.size());
        c.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
        QElapsedTimer t;
        t.start();
        c.s->request(0, content.size());
        QTRY_COMPARE_WITH_TIMEOUT(c.done, qint64(content.size()), 20000);
        QVERIFY(c.got == content);
        // 512 KiB at 80 KiB/s with half a second of burst: 6 s
        QVERIFY2(t.elapsed() > 5500, qPrintable(QString::number(t.elapsed())));
        // review of 7a1cfb8: the ratio rule is asked first, so the limiter gave no token that was not used
        QCOMPARE(l.acquiredDown, l.fileDown);
        l.up = 0;
        QCOMPARE(b.p->hub()->ratioGrant(1 << 20, &l), qint64(1 << 20));
    }

    // Bug 7: the uploader keeps a place 30 min after a lost connection, and a slot 30 s after its stream closed
    // 12.2, 12.3 as the uploader: a piece that cannot be read, or not within 45 s, is cleared from `have` and its
    // ranges are no longer outstanding, the stream stays; the block being read counts as outstanding; more ranges
    // than allowed are DENIED; BadBlock is acted on only for a block sent lately, once per block, never answered
    // second audit, bug 1 (5.1, 12.3): while the payload of a Block is written over many turns (a slow upload
    // limit), the uploader's other frames (HashAnswer, FileStatus, an Error that ends the stream) wait for its end;
    // read byte by byte as the downloader does, every Block holds exactly its file bytes
    void controlFramesWaitForTheBlock_data()
    {
        QTest::addColumn<qint64>("size");
        QTest::addColumn<int>("values");
        QTest::newRow("small file") << 4 * kBlock << 4;
        // 10,000 blocks (2.4 GiB, zeros after the first 4 blocks): a HashAnswer of 9,000 values is 288 KiB,
        // longer than a Block, as the authors named it (files of more than 1 GiB of values)
        QTest::newRow("hash answer longer than a block") << 10000 * kBlock << 9000;
    }
    void controlFramesWaitForTheBlock()
    {
        QFETCH(qint64, size);
        QFETCH(int, values);
        SlowUp slow;
        User a;
        a.limiter = &slow;
        a.make();
        const QByteArray content = randomBytes(int(4 * kBlock));
        const SharedFile sf = size == content.size() ? a.lib.add("debian-test.iso", content) : a.lib.addSparse("debian-test.iso", content, size);
        // [ed3k-12] the tree known as after a restart: this function is about the uploader's frames, not about the
        // first-start pass (idle priority: beside busy programs it may not read 2.4 GiB within any limit)
        QElapsedTimer treeTime;
        treeTime.start();
        const QByteArray root = knownTree(a.dir.filePath("ed3k"), a.lib, sf);
        qInfo("tree of %lld blocks computed by the test in %lld ms", (long long)((size + kBlock - 1) / kBlock), (long long)treeTime.elapsed());
        const int readsBefore = ShareIndex::s_reads;
        a.p->setSharedFiles({sf});
        a.p->start();
        QCOMPARE(a.p->share()->files().size(), 1);                 // at once, from roots.txt
        QCOMPARE(a.p->share()->files().cbegin()->root, root);
        QCOMPARE(a.p->share()->waiting(), 0);                      // nothing for the pass to read
        QCOMPARE(int(ShareIndex::s_reads), readsBefore);
        qint64 fileUp = 0;
        QObject::connect(a.p->uploads(), &Uploads::fileBytes, a.p->uploads(), [&](qint64 n) { fileUp += n; });
        Node::Options o;
        o.network = kNet;
        Node d(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        d.start(s);
        QPointer<QuicConn> c;
        d.reach(PeerAddr{a.p->node()->id(), a.p->node()->adopted(), {}}, [&](QuicConn *x) { c = x; });
        QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        struct In { int type; QByteArray body, raw; };
        QList<In> in;
        bool broken = false, ended = false;
        FrameReader r;
        QuicStream *q = c->openStream();
        QObject::connect(q, &QuicStream::readyRead, q, [&] {
            r.feed(q->readAll());
            for (;;) {
                if (!in.isEmpty() && in.last().type == int(Msg::Block)) {
                    BlockMsg b;
                    b.parse(in.last().body);
                    if (in.last().raw.size() < qsizetype(b.size)) {
                        in.last().raw += r.takeRaw(qint64(b.size) - in.last().raw.size());
                        if (in.last().raw.size() < qsizetype(b.size)) return;
                    }
                }
                int t = 0;
                QByteArray body;
                const auto res = r.next(&t, &body);
                if (res == FrameReader::NeedMore) return;
                if (res != FrameReader::Frame) {
                    broken = true;
                    return;
                }
                in << In{t, body, {}};
                if (t == int(Msg::Error)) ended = true;
            }
        });
        FileRequestMsg m;
        m.root = root;
        q->write(frame(Msg::FileRequest, m.encode()));
        QTRY_VERIFY_WITH_TIMEOUT(!in.isEmpty(), 10000);
        const auto blocksOk = [&] {
            for (const In &i : std::as_const(in)) {
                if (i.type != int(Msg::Block)) continue;
                BlockMsg b;
                if (!b.parse(i.body) || b.plain || i.raw != content.mid(qsizetype(b.offset), qsizetype(b.size))) return false;
            }
            return true;
        };
        const auto count = [&](Msg type) {
            int n = 0;
            for (const In &i : std::as_const(in)) n += i.type == int(type);
            return n;
        };
        BlockRequestMsg br;
        br.raw = true;
        for (int b = 0; b < 3; ++b) {
            br.offset << quint64(b * kBlock);
            br.length << quint64(kBlock);
        }
        q->write(frame(Msg::BlockRequest, br.encode()));
        QTRY_COMPARE_WITH_TIMEOUT(count(Msg::Block), 1, 5000);   // the first Block's header: its payload is on its way
        HashRequestMsg h;
        h.count = quint32(values);
        q->write(frame(Msg::HashRequest, h.encode()));           // answered while the payload is written
        FileRequestMsg again;
        again.wantSources = 1;
        q->write(frame(Msg::FileRequest, again.encode()));       // a FileStatus, likewise
        QTRY_VERIFY_WITH_TIMEOUT((count(Msg::HashAnswer) == 1 && count(Msg::FileStatus) >= 2) || broken, 10000);
        QTRY_VERIFY_WITH_TIMEOUT((count(Msg::Block) == 3 && in.last().raw.size() == kBlock) || broken, 10000);
        QVERIFY(!broken);
        QVERIFY(blocksOk());
        for (const In &i : std::as_const(in)) {
            HashAnswerMsg ha;
            if (i.type != int(Msg::HashAnswer)) continue;
            QVERIFY(ha.parse(i.body));
            QCOMPARE(ha.cvs.size(), qsizetype(values) * 32);
            QVERIFY(i.body.size() > (values > 4 ? kBlock : 0));
            QVERIFY(verifyValues(root, size, 0, ha.cvs, ha.proof));
        }
        // an Error that ends the stream mid-block (a BlockRequest over the limit of outstanding blocks) also
        // waits: the Block is finished first
        BlockRequestMsg more;
        more.raw = true;
        more.offset << quint64(3 * kBlock);
        more.length << quint64(kBlock);
        q->write(frame(Msg::BlockRequest, more.encode()));
        QTRY_COMPARE_WITH_TIMEOUT(count(Msg::Block), 4, 5000);
        BlockRequestMsg bad;
        bad.offset << quint64(1);                                // not at a block: MALFORMED
        bad.length << quint64(kBlock);
        q->write(frame(Msg::BlockRequest, bad.encode()));
        QTRY_VERIFY_WITH_TIMEOUT(ended || broken, 10000);
        QVERIFY(!broken);
        QCOMPARE(in[in.size() - 2].type, int(Msg::Block));
        QCOMPARE(in[in.size() - 2].raw.size(), kBlock);
        QVERIFY(blocksOk());
        QCOMPARE(a.p->uploads()->badChecks(), 0);
        // the rest of the Block, written when the stream ended, is counted like the rest (fix round, 7b)
        QCOMPARE(fileUp, 4 * kBlock);
        QCOMPARE(slow.sent, 4 * kBlock);
    }

    // second fix round, N5: a downloader that asks for another file while a Block is on its way gets the rest of
    // that Block on the old stream, counted like every other file byte (traffic, file bytes)
    void switchingFilesFinishesTheBlock()
    {
        SlowUp slow;
        User a;
        a.limiter = &slow;
        a.make();
        const QByteArray one = randomBytes(int(2 * kBlock)), two = randomBytes(int(kBlock));
        a.p->setSharedFiles({a.lib.add("debian-one.iso", one), a.lib.add("debian-two.iso", two)});
        a.p->start();
        QTRY_VERIFY_WITH_TIMEOUT(a.p->share()->files().size() == 2, 120000);
        const QByteArray r1 = mx::hash::Blake3::hash(one), r2 = mx::hash::Blake3::hash(two);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + r1.toHex())), 10000);   // (one block: no tree)
        qint64 fileUp = 0;
        QObject::connect(a.p->uploads(), &Uploads::fileBytes, a.p->uploads(), [&](qint64 n) { fileUp += n; });
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(r1);
        QTRY_VERIFY_WITH_TIMEOUT(!d.in.isEmpty(), 10000);
        d.ask({0});
        QTRY_COMPARE_WITH_TIMEOUT(d.blocks(0), 1, 5000);          // the header: its payload is on its way
        QuicStream *q2 = d.c->openStream();                       // another file, on a new stream
        FileRequestMsg m;
        m.root = r2;
        q2->write(frame(Msg::FileRequest, m.encode()));
        const auto rest = [&] {
            for (const RawDown::In &i : std::as_const(d.in))
                if (i.type == int(Msg::Block)) return i.raw.size();
            return qsizetype(0);
        };
        QTRY_COMPARE_WITH_TIMEOUT(rest(), qsizetype(kBlock), 10000);
        for (const RawDown::In &i : std::as_const(d.in))
            if (i.type == int(Msg::Block)) QVERIFY(i.raw == one.left(int(kBlock)));
        QTRY_COMPARE_WITH_TIMEOUT(fileUp, kBlock, 5000);
        QCOMPARE(slow.sent, kBlock);
    }

    // third audit, L5 (12.2): a BlockRequest naming the block being read (or sent), or one block twice, is MALFORMED
    void blockRequestNamesABlockOnce()
    {
        Node::setSecondForTests(1000);
        User a;
        const QByteArray root = share(a, 4);
        QVERIFY(!root.isEmpty());
        RawDown e;
        QVERIFY(e.connectTo(a.p->node()));
        e.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(e.lastRank(), 0, 10000);
        a.lib.hangAt = kBlock;                           // its read takes 3 s
        e.ask({quint64(kBlock)});
        QTest::qWait(300);
        e.ask({quint64(kBlock)});
        QTRY_COMPARE_WITH_TIMEOUT(e.errors(Err::Malformed), 1, 3000);
        a.lib.hangAt = -1;
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        d.ask({quint64(2 * kBlock), quint64(2 * kBlock)});
        QTRY_COMPARE_WITH_TIMEOUT(d.errors(Err::Malformed), 1, 3000);
    }

    // third audit, L3 (12.5 "While connected"): a changed `have` (a piece unreadable) goes at once to a peer with
    // ranges of that piece outstanding, to another slot holder at most once per 5 min, and to a queued peer not
    // before its 30 min ping
    void haveChangesAsTwelveFiveSays()
    {
        Node::setSecondForTests(40);                   // 45 s are 1.8 s, 5 min 12 s, 10 min 24 s, 30 min 72 s
        User a;
        const QByteArray content = randomBytes(int(2 * kPiece));
        a.p->setSharedFiles({a.lib.add("debian-test.iso", content)});
        a.p->start();
        const QByteArray root = mx::hash::Blake3::hash(content);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + root.toHex())), 10000);
        std::vector<std::unique_ptr<RawDown>> d(5);
        for (auto &x : d) {
            x = std::make_unique<RawDown>();
            QVERIFY(x->connectTo(a.p->node()));
            x->open(root);
            QTRY_VERIFY_WITH_TIMEOUT(x->lastRank() >= 0, 10000);
        }
        QCOMPARE(d[4]->lastRank(), 1);                  // 4 slots: the fifth waits
        a.lib.hangAt = 2 * kBlock;
        d[0]->ask({quint64(2 * kBlock)});
        QTRY_COMPARE_WITH_TIMEOUT(d[0]->lastHave(), QByteArray::fromHex("fe"), 4000);   // at once
        QTRY_COMPARE_WITH_TIMEOUT(d[1]->lastHave(), QByteArray::fromHex("fe"), 1000);   // its first in 5 min
        QElapsedTimer t;
        t.start();
        a.lib.hangAt = kPiece + kBlock;
        d[2]->ask({quint64(kPiece + kBlock)});
        QTRY_COMPARE_WITH_TIMEOUT(d[2]->lastHave(), QByteArray::fromHex("fc"), 8000);
        QTest::qWait(200);
        QCOMPARE(d[1]->lastHave(), QByteArray::fromHex("fe"));   // not again within 5 min
        QTRY_COMPARE_WITH_TIMEOUT(d[1]->lastHave(), QByteArray::fromHex("fc"), 14000);
        QVERIFY2(t.elapsed() >= 11000, qPrintable(QString::number(t.elapsed())));
        QCOMPARE(d[4]->lastHave(), QByteArray());       // the queued one: only what its first FileStatus said
        a.lib.hangAt = -1;
    }

    // second audit, bug 7 (12.2): a piece that could not be read is told to every peer of the file at once, and
    // so is its return after 10 min; 45 s count from the start of a read, not from its queueing behind others;
    // a read that hangs on a held slot (its stream closed) still counts as unreadable
    void unreadablePiecesToldToAll()
    {
        Node::setSecondForTests(5);                    // 45 s are 225 ms, 10 min 3 s
        User a;
        const QByteArray content = randomBytes(int(2 * kPiece));
        a.p->setSharedFiles({a.lib.add("debian-test.iso", content)});
        a.p->start();
        const QByteArray root = mx::hash::Blake3::hash(content);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + root.toHex())), 10000);
        RawDown d1, d2, d3;
        QVERIFY(d1.connectTo(a.p->node()) && d2.connectTo(a.p->node()) && d3.connectTo(a.p->node()));
        d1.open(root);
        d2.open(root);
        d3.open(root);
        QTRY_VERIFY_WITH_TIMEOUT(!d1.in.isEmpty() && !d2.in.isEmpty() && !d3.in.isEmpty(), 10000);
        // d1 and d2 read a block that hangs 3 s: both reading threads busy. d3's block of piece 1 waits for a
        // thread longer than 45 s here, which does not make it unreadable
        a.lib.hangAt = 2 * kBlock;
        d1.ask({quint64(2 * kBlock)});
        d2.ask({quint64(2 * kBlock)});
        QTest::qWait(100);
        d3.ask({quint64(kPiece + kBlock)});
        // the hung reads: piece 0 unreadable, told to every peer of the file, d3 included
        QTRY_COMPARE_WITH_TIMEOUT(d3.lastHave(), QByteArray::fromHex("fe"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(d1.lastHave(), QByteArray::fromHex("fe"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(d2.lastHave(), QByteArray::fromHex("fe"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(d3.blocks(kPiece + kBlock), 1, 10000);
        QCOMPARE(d3.lastHave(), QByteArray::fromHex("fe"));          // piece 1 never cleared
        a.lib.hangAt = -1;
        // after 10 min the piece is read again: every peer is told (`have` empty: the complete file)
        QTRY_COMPARE_WITH_TIMEOUT(d1.lastHave(), QByteArray(), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(d2.lastHave(), QByteArray(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(d3.lastHave(), QByteArray(), 10000);
        // bug 10: when each Block went out is kept 10 min (what BadBlock checks), not for the stream's life
        QTRY_COMPARE_WITH_TIMEOUT(a.p->uploads()->sentAtSize(d3.n->id()), 0, 5000);
        // a read that hangs while the slot is held: d1 asks, then closes its stream at once
        a.lib.hangAt = kPiece + 2 * kBlock;
        d1.ask({quint64(kPiece + 2 * kBlock)});
        QTest::qWait(50);
        d1.q->finish();
        QTRY_COMPARE_WITH_TIMEOUT(d2.lastHave(), QByteArray::fromHex("fd"), 10000);
        a.lib.hangAt = -1;
        QTest::qWait(3500);                            // the hung read is over
        Node::setSecondForTests(1000);
    }

    // second audit, bug 10 (12.5): the time a slot is held for a new stream does not count as idle; a new stream
    // late in the hold has its 30 s to ask a range, then the rule runs as before
    void lateStreamInTheHold()
    {
        Node::setSecondForTests(1000);                 // the idle rule counts real seconds
        User a;
        const QByteArray content = randomBytes(int(2 * kBlock));
        a.p->setSharedFiles({a.lib.add("debian-test.iso", content)});
        a.p->start();
        const QByteArray root = mx::hash::Blake3::hash(content);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + root.toHex())), 10000);
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        d.ask({0});
        QTRY_COMPARE_WITH_TIMEOUT(d.blocks(0), 1, 10000);
        d.q->finish();                                 // the slot is held 30 s
        QTest::qWait(15000);
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 2000);
        // 20 s on the new stream, nothing asked: 35 s since the last range, 20 s of them outside the hold
        QTest::qWait(20000);
        QCOMPARE(d.lastRank(), 0);
    }

    // second audit, bug 10: hash values sent and BadBlock reports count over the last 24 h, sliding, not in a
    // fixed day that starts again all at once
    void slidingDay()
    {
        Uploads::Hourly h;
        Uploads::addNow(h, "k", 10);
        Node::s_nowShift = 12 * 3600000LL;
        Uploads::addNow(h, "k", 5);
        QCOMPARE(Uploads::lastDay(h, "k"), 15);
        Node::s_nowShift = 25 * 3600000LL;             // the first is a day old, the second not
        QCOMPARE(Uploads::lastDay(h, "k"), 5);
        Node::s_nowShift = 37 * 3600000LL;
        QCOMPARE(Uploads::lastDay(h, "k"), 0);
        QVERIFY(h.isEmpty());
        Node::s_nowShift = 0;
    }

    void uploaderReadsAndBadBlocks()
    {
        Node::setSecondForTests(20);                   // 45 s are 0.9 s
        User a;
        const QByteArray content = randomBytes(int(2 * kPiece));
        a.p->setSharedFiles({a.lib.add("debian-test.iso", content)});
        a.p->start();
        const QByteArray root = mx::hash::Blake3::hash(content);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + root.toHex())), 10000);
        a.lib.failAt = kPiece + 3 * kBlock;
        a.lib.hangAt = 2 * kBlock;
        Node::Options o;
        o.network = kNet;
        Node d(Identity::generate(), o);
        auto *s = new QUdpSocket;
        QVERIFY(s->bind(QHostAddress::LocalHost, 0));
        d.start(s);
        QPointer<QuicConn> c;
        d.reach(PeerAddr{a.p->node()->id(), a.p->node()->adopted(), {}}, [&](QuicConn *x) { c = x; });
        QTRY_VERIFY_WITH_TIMEOUT(c, 10000);
        struct In { int type; QByteArray body, raw; };
        QList<In> in;
        FrameReader r;
        QuicStream *q = nullptr;
        const auto open = [&] {
            in.clear();
            r = FrameReader();
            q = c->openStream();
            QObject::connect(q, &QuicStream::readyRead, q, [&, q] {
                r.feed(q->readAll());
                for (;;) {
                    if (!in.isEmpty() && in.last().type == int(Msg::Block)) {
                        BlockMsg b;
                        b.parse(in.last().body);
                        if (in.last().raw.size() < qsizetype(b.size)) {
                            in.last().raw += r.takeRaw(qint64(b.size) - in.last().raw.size());
                            if (in.last().raw.size() < qsizetype(b.size)) return;
                        }
                    }
                    int t = 0;
                    QByteArray body;
                    if (r.next(&t, &body) != FrameReader::Frame) return;
                    in << In{t, body, {}};
                }
            });
            FileRequestMsg m;
            m.root = root;
            q->write(frame(Msg::FileRequest, m.encode()));
        };
        const auto ask = [&](QList<quint64> offs) {
            BlockRequestMsg m;
            for (quint64 o : offs) {
                m.offset << o;
                m.length << quint64(kBlock);
            }
            q->write(frame(Msg::BlockRequest, m.encode()));
        };
        const auto lastHave = [&]() -> QByteArray {
            for (qsizetype i = in.size() - 1; i >= 0; --i) {
                FileStatusMsg f;
                if (in[i].type == int(Msg::FileStatus) && f.parse(in[i].body) && f.have) return *f.have;
            }
            return "none";
        };
        open();
        QTRY_VERIFY_WITH_TIMEOUT(!in.isEmpty(), 10000);
        ask({quint64(kPiece + 3 * kBlock)});           // unreadable
        QTRY_COMPARE_WITH_TIMEOUT(lastHave(), QByteArray::fromHex("fd"), 10000);
        ask({0});                                      // the stream goes on
        QTRY_VERIFY_WITH_TIMEOUT(!in.isEmpty() && in.last().type == int(Msg::Block) && in.last().raw.size() == kBlock, 10000);
        QCOMPARE(in.last().raw, content.left(int(kBlock)));
        const auto bad = [&](quint64 off) {
            BlockMsg b;
            b.offset = off;
            q->write(frame(Msg::BadBlock, b.encode()));
        };
        const qsizetype frames = in.size();
        bad(0);
        QTRY_COMPARE_WITH_TIMEOUT(a.p->uploads()->badChecks(), 1, 5000);
        bad(0);                                        // the same block within the hour
        bad(quint64(kBlock));                          // never sent to it
        QTest::qWait(500);
        QCOMPARE(a.p->uploads()->badChecks(), 1);
        QCOMPARE(in.size(), frames);                   // never answered
        // the block being read is outstanding: with 16 more, 17
        ask({quint64(2 * kBlock)});
        QList<quint64> more;
        for (int i = 4; i < 16; ++i) more << quint64(i * kBlock);
        for (int i = 16; i < 20; ++i) more << quint64(i * kBlock);
        ask(more);
        QTRY_VERIFY_WITH_TIMEOUT(!in.isEmpty() && in.last().type == int(Msg::Error), 10000);
        ErrorMsg e;
        QVERIFY(e.parse(in.last().body));
        QCOMPARE(e.code, Err::Denied);
        // a read that hangs counts as unreadable after 45 s
        open();
        QTRY_VERIFY_WITH_TIMEOUT(!in.isEmpty(), 10000);
        QCOMPARE(lastHave(), QByteArray::fromHex("fd"));   // told at once in the first FileStatus
        ask({quint64(2 * kBlock)});
        QTRY_COMPARE_WITH_TIMEOUT(lastHave(), QByteArray::fromHex("fc"), 10000);
        // more ranges than may be outstanding in one request: DENIED, not MALFORMED
        open();
        QTRY_VERIFY_WITH_TIMEOUT(!in.isEmpty(), 10000);
        QList<quint64> many;
        for (int i = 0; i < 70; ++i) many << quint64((i % 32) * kBlock);
        ask(many);
        QTRY_VERIFY_WITH_TIMEOUT(!in.isEmpty() && in.last().type == int(Msg::Error), 10000);
        QVERIFY(e.parse(in.last().body));
        QCOMPARE(e.code, Err::Denied);
    }
    // 12.4: a HashRequest not answered within 30 s, or answered NOT_FOUND, is not asked again on that stream;
    // 12.5: only block bytes are progress, a FileStatus now and then does not keep a stalled stream
    void hashesAndStall()
    {
        Node::setSecondForTests(20);                   // 30 s are 0.6 s, 60 s 1.2 s
        User b;
        b.p->start();
        {
            FakeUp up(randomBytes(int(3 * kBlock)));
            up.hashMode = 1;
            Client c(b.p->openSource("d", hashesOf(up.root), up.content.size(), up.source()), up.content.size());
            auto *src = static_cast<Ed3kSource *>(c.s.get());
            c.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
            c.s->request(0, kBlock);
            QTRY_VERIFY_WITH_TIMEOUT(src->waitsForValues(), 5000);
            QTest::qWait(900);                         // 45 s
            QVERIFY(!src->waitsForValues());           // given up after 30 s
            QTRY_COMPARE_WITH_TIMEOUT(c.s->state(), RangeSource::Failed, 5000);
            QCOMPARE(up.hashRequests, 1);
        }
        {
            FakeUp up(randomBytes(int(3 * kBlock)));
            up.hashMode = 2;
            Client c(b.p->openSource("d", hashesOf(up.root), up.content.size(), up.source()), up.content.size());
            c.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
            c.s->request(0, kBlock);
            QTRY_COMPARE_WITH_TIMEOUT(up.hashRequests, 1, 5000);
            QTRY_COMPARE_WITH_TIMEOUT(c.s->state(), RangeSource::Failed, 5000);
            QCOMPARE(up.hashRequests, 1);              // not asked again on that stream
        }
        {
            FakeUp up(randomBytes(int(kBlock)));       // one block: no values needed
            up.hold = true;
            Client c(b.p->openSource("d", hashesOf(up.root), up.content.size(), up.source()), up.content.size());
            c.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
            QObject::connect(&up.pinger, &QTimer::timeout, &up.pinger, [&] {
                if (!up.streams.isEmpty() && up.streams.last()) up.status(up.streams.last(), false, 0, 0);
            });
            up.pinger.start(200);                      // every 10 s
            c.s->request(0, kBlock);
            QTRY_COMPARE_WITH_TIMEOUT(c.s->state(), RangeSource::Failed, 5000);
            QCOMPARE(c.s->stateText(), QString("Timed Out"));
        }
    }
    // second audit, bug 2 (12.4): the answer to a HashRequest given up after 30 s is used when it proves out and
    // dropped when not; neither is a fault of the source, which is not avoided
    void lateHashAnswer()
    {
        Node::setSecondForTests(20);                   // 30 s are 0.6 s
        User b;
        b.p->start();
        // 3, 4 and 8 blocks: the final one comes first (fourth fix round, 2), then the fake uploader writes the
        // others into the stream at once. With 3 the transfer stalled until OpenSSL's next deadline: data taken in
        // by the last SSL_handle_events of a pump waited for no reader (fifth fix round, T)
        for (const qint64 blocks : {3, 4, 8})
        for (const int mode : {3, 4}) {
            FakeUp up(randomBytes(int(blocks * kBlock)));
            up.hashMode = mode;
            up.hashDelay = 900;                        // 45 s
            Client c(b.p->openSource("d", hashesOf(up.root), up.content.size(), up.source()), up.content.size());
            auto *src = static_cast<Ed3kSource *>(c.s.get());
            c.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
            c.s->request(0, blocks * kBlock);
            QTRY_VERIFY_WITH_TIMEOUT(src->waitsForValues(), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(!src->waitsForValues(), 5000);           // given up after 30 s
            if (mode == 3) {                                                    // used: the file comes
                QTRY_VERIFY2_WITH_TIMEOUT(c.done == blocks * kBlock, qPrintable(c.s->stateText()), 10000);
                QVERIFY(c.got == up.content);
            } else {
                QTest::qWait(1500);
            }
            QVERIFY2(c.s->stateText() != "Wrong hash values", qPrintable(c.s->stateText()));
            QVERIFY(!b.p->hub()->avoided(up.root, up.n->id()));
        }
        Node::setSecondForTests(1000);
    }

    void uploaderKeepsPlaces()
    {
        Node::setSecondForTests(20);                   // 30 s are 0.6 s, 30 min 36 s
        User a;
        const QByteArray content = randomBytes(2 * int(kBlock));
        a.p->setSharedFiles({a.lib.add("debian-test.iso", content)});
        a.p->start();
        const FileHashes h = hashesOf(mx::hash::Blake3::hash(content));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 10000);
        std::vector<std::unique_ptr<User>> users;
        std::vector<std::unique_ptr<Client>> cs;
        for (int i = 0; i < 6; ++i) {                  // four slots, then the queue
            users.push_back(std::make_unique<User>());
            users.back()->p->start();
            cs.push_back(std::make_unique<Client>(users.back()->p->openSource("d", h, content.size(), sourceOf(a)), content.size()));
            cs.back()->s->open();
            QTRY_VERIFY_WITH_TIMEOUT(cs.back()->ready() || cs.back()->s->state() == RangeSource::Queued, 10000);
        }
        QCOMPARE(cs[4]->s->stateText(), QString("Remotely Queued (1)"));
        QCOMPARE(cs[5]->s->stateText(), QString("Remotely Queued (2)"));
        // the first in the queue loses its connection and comes back: first again
        users[4]->p->stop();
        QTest::qWait(300);
        users[4]->p->start();
        cs[4] = std::make_unique<Client>(users[4]->p->openSource("d", h, content.size(), sourceOf(a)), content.size());
        cs[4]->s->open();
        QTRY_COMPARE_WITH_TIMEOUT(cs[4]->s->state(), RangeSource::Queued, 10000);
        QCOMPARE(cs[4]->s->stateText(), QString("Remotely Queued (1)"));
        // a slot holder closes its stream and opens a new one within 30 s: the slot is still its own
        cs[0]->s->close();
        cs[0] = std::make_unique<Client>(users[0]->p->openSource("d", h, content.size(), sourceOf(a)), content.size());
        cs[0]->s->open();
        QTRY_VERIFY_WITH_TIMEOUT(cs[0]->ready(), 10000);
        QCOMPARE(cs[4]->s->state(), RangeSource::Queued);
        // one that does not come back within 30 s loses the slot: the first in the queue gets it
        cs[1]->s->close();
        QTRY_VERIFY_WITH_TIMEOUT(cs[4]->ready(), 10000);
        QCOMPARE(cs[5]->s->state(), RangeSource::Queued);
    }

    // review of 7a1cfb8, 4: a slot holder that loses its connection and comes back had its turn: it waits behind
    // those who were waiting
    void slotHolderBackWaitsBehind()
    {
        Node::setSecondForTests(20);
        User a;
        const QByteArray content = randomBytes(2 * int(kBlock));
        a.p->setSharedFiles({a.lib.add("debian-test.iso", content)});
        a.p->start();
        const FileHashes h = hashesOf(mx::hash::Blake3::hash(content));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(a.dir.filePath("ed3k/trees/" + h.blake3.toHex())), 10000);
        std::vector<std::unique_ptr<User>> users;
        std::vector<std::unique_ptr<Client>> cs;
        for (int i = 0; i < 6; ++i) {
            users.push_back(std::make_unique<User>());
            users.back()->p->start();
            cs.push_back(std::make_unique<Client>(users.back()->p->openSource("d", h, content.size(), sourceOf(a)), content.size()));
            cs.back()->s->open();
            QTRY_VERIFY_WITH_TIMEOUT(cs.back()->ready() || cs.back()->s->state() == RangeSource::Queued, 10000);
        }
        QVERIFY(cs[0]->ready());
        QCOMPARE(cs[5]->s->stateText(), QString("Remotely Queued (2)"));
        users[0]->p->stop();                           // the holder's connection is lost mid-turn
        QTRY_VERIFY_WITH_TIMEOUT(cs[4]->ready(), 10000);
        QCOMPARE(cs[5]->s->state(), RangeSource::Queued);       // first in the queue now
        users[0]->p->start();
        cs[0] = std::make_unique<Client>(users[0]->p->openSource("d", h, content.size(), sourceOf(a)), content.size());
        cs[0]->s->open();
        QTRY_COMPARE_WITH_TIMEOUT(cs[0]->s->state(), RangeSource::Queued, 10000);
        QCOMPARE(cs[0]->s->stateText(), QString("Remotely Queued (2)"));   // behind it
    }

    // 12.5 (spec 334c62b): after FileRequest{done}, or a `have` showing the complete file, the slot is released
    // without hold and the queue entry dropped (no place kept); without either the slot is held 30 s
    void doneReleasesAtOnce()
    {
        Node::setSecondForTests(1000);
        User a;
        const QByteArray root = share(a, 2);
        QVERIFY(!root.isEmpty());
        Uploads *up = a.p->uploads();
        RawDown d, e, f;
        for (RawDown *x : {&d, &e, &f}) {
            QVERIFY(x->connectTo(a.p->node()));
            x->open(root);
            QTRY_COMPARE_WITH_TIMEOUT(x->lastRank(), 0, 10000);
        }
        FileRequestMsg done;
        done.done = true;
        d.send(Msg::FileRequest, done.encode());        // fourth fix round, 10: released when it arrives
        QTRY_VERIFY_WITH_TIMEOUT(!up->queuedForTests(d.n->id()), 3000);
        QVERIFY(!up->placeKeptForTests(d.n->id()));
        d.q->finish();
        FileRequestMsg have;
        have.have = QByteArray(1, char(0x01));          // the one piece: complete
        f.send(Msg::FileRequest, have.encode());
        f.q->finish();
        QTRY_VERIFY_WITH_TIMEOUT(!up->queuedForTests(f.n->id()), 3000);
        QVERIFY(!up->placeKeptForTests(f.n->id()));
        e.q->finish();                                  // neither: the slot is held for a new stream
        QTRY_VERIFY_WITH_TIMEOUT(up->holdUntilForTests(e.n->id()) > 0, 3000);
        QVERIFY(up->queuedForTests(e.n->id()));
    }

    // [net-611] a file that leaves the list ends its uploads at once, running and queued, the downloader told DENIED;
    // the row says why: its folder is switched off for ed3k (the library still shares it), or no longer shared
    void filesLeavingEndUploads_data()
    {
        QTest::addColumn<bool>("folderOff");
        QTest::newRow("its folder switched off for ed3k") << true;
        QTest::newRow("no longer shared") << false;
    }
    void filesLeavingEndUploads()
    {
        QFETCH(bool, folderOff);
        Node::setSecondForTests(1000);
        User a;
        const QByteArray root = share(a, 4);
        QVERIFY(!root.isEmpty());
        QList<TransferInfo> ended;
        QObject::connect(a.p.get(), &NetworkPlugin::uploadChanged, a.p.get(), [&](const TransferInfo &t) {
            if (t.state == TransferState::Completed) ended << t;
        });
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        d.ask({0});
        QTRY_COMPARE_WITH_TIMEOUT(d.blocks(0), 1, 10000);
        a.lib.offHereToo = folderOff;
        a.p->setSharedFiles({});
        QCOMPARE(ended.size(), 1);   // at once, not at its next request
        const QString why = folderOff ? QStringLiteral("Stopped: its folder is switched off for this network") : QStringLiteral("No longer shared");
        QVERIFY2(ended.first().statusText == why, qPrintable(QString(ended.first().statusText)));
        QTRY_COMPARE_WITH_TIMEOUT(d.errors(Err::Denied), 1, 5000);
        d.ask({quint64(kBlock)});
        QTest::qWait(300);
        QCOMPARE(d.blocks(kBlock), 0);
        QCOMPARE(ended.size(), 1);
    }

    // 12.1 (spec 334c62b): a stream the uploader closes with a file-level error while a HashRequest is unanswered:
    // DENIED, never a bare NOT_FOUND, which a downloader reads as the HashRequest's answer (fourth fix round, 11)
    void closingErrorWithAHashRequest()
    {
        Node::setSecondForTests(1000);
        User a;
        const QByteArray root = share(a, 2);
        QVERIFY(!root.isEmpty());
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        a.p->setSharedFiles({});                        // no longer shared
        HashRequestMsg h;
        h.first = 0;
        h.count = 2;
        d.send(Msg::HashRequest, h.encode());
        QTRY_COMPARE_WITH_TIMEOUT(d.errors(Err::Denied), 1, 5000);
        QCOMPARE(d.errors(Err::NotFound), 0);
        // a FileRequest with a HashRequest behind it in the same write, for a file not shared: DENIED too; alone,
        // NOT_FOUND
        // fifth fix round: only a HashRequest behind it makes it DENIED; another frame behind it does not
        for (const int behind : {0, 1, 2}) {            // a HashRequest, nothing, a BlockRequest
            const bool pipelined = behind == 0;
            RawDown e;
            QVERIFY(e.connectTo(a.p->node()));
            QPointer<QuicStream> q = e.c->openStream();
            QVERIFY(q);
            QByteArray got;
            QObject::connect(q, &QuicStream::readyRead, q, [&] { got += q->readAll(); });
            FileRequestMsg m;
            m.root = randomBytes(32);
            BlockRequestMsg br;
            br.offset << 0;
            br.length << quint64(kBlock);
            q->write(frame(Msg::FileRequest, m.encode())
                     + (behind == 0 ? frame(Msg::HashRequest, h.encode()) : behind == 2 ? frame(Msg::BlockRequest, br.encode()) : QByteArray()));
            ErrorMsg err;
            QTRY_VERIFY_WITH_TIMEOUT([&] {
                FrameReader r;
                r.feed(got);
                int t = 0;
                QByteArray b;
                return r.next(&t, &b) == FrameReader::Frame && t == int(Msg::Error) && err.parse(b);
            }(), 5000);
            QCOMPARE(int(err.code), int(pipelined ? Err::Denied : Err::NotFound));
        }
    }

    // 12.5 (spec 334c62b): a download that no longer wants the file from this uploader (done, cancelled, banned,
    // left the queue) sends FileRequest{done} before closing; a paused one does not
    void downloaderSaysDone()
    {
        Node::setSecondForTests(1000);
        for (const QString &code : {QString("done"), RangeSource::closeCancelled(), RangeSource::closePaused()}) {
            FakeUp up(randomBytes(2 * int(kBlock)));
            User b;
            b.p->start();
            Client c(b.p->openSource("d", hashesOf(up.root), up.content.size(), up.source()), up.content.size());
            c.s->open();
            QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
            const qsizetype before = up.requests.size();
            c.s->setCloseReason(code, {});
            c.s->close();
            const bool says = code != RangeSource::closePaused();
            QTest::qWait(500);
            QCOMPARE(up.requests.size(), before + (says ? 1 : 0));
            if (says) QVERIFY(up.requests.last().done);
        }
    }

    // 12.5 (spec 334c62b): at most 16 queue entries per host and 64 per site, BUSY beyond (here 2 and 3; loopback
    // counts as an address of its own, not exempt)
    void entriesPerHostAndSite()
    {
        Node::setSecondForTests(1000);
        User a;
        const QByteArray root = share(a, 2);
        QVERIFY(!root.isEmpty());
        Uploads *up = a.p->uploads();
        up->privateExempt = false;
        up->entriesPerHost = 2;
        RawDown d[5];
        for (int i = 0; i < 3; ++i) {
            QVERIFY(d[i].connectTo(a.p->node()));
            d[i].open(root);
        }
        QTRY_COMPARE_WITH_TIMEOUT(d[2].errors(Err::Busy), 1, 5000);
        QCOMPARE(d[0].lastRank(), 0);
        QCOMPARE(d[1].lastRank(), 0);
        up->entriesPerHost = 10;
        up->entriesPerSite = 3;
        for (int i = 3; i < 5; ++i) {
            QVERIFY(d[i].connectTo(a.p->node()));
            d[i].open(root);
        }
        QTRY_COMPARE_WITH_TIMEOUT(d[4].errors(Err::Busy), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(d[3].lastRank() >= 0, 5000);
        QCOMPARE(d[3].errors(Err::Busy), 0);
        // fourth fix round, 9: one site stays under half of the queue, whatever entriesPerSite says
        up->entriesPerSite = 64;
        up->maxQueue = 7;                               // a site 3
        RawDown e;
        QVERIFY(e.connectTo(a.p->node()));
        e.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(e.errors(Err::Busy), 1, 5000);
        up->maxQueue = 9;                               // a site 4
        RawDown f;
        QVERIFY(f.connectTo(a.p->node()));
        f.open(root);
        QTRY_VERIFY_WITH_TIMEOUT(f.lastRank() >= 0, 5000);
        QCOMPARE(f.errors(Err::Busy), 0);
        // fifth fix round: a queue of 1 or 2 still takes one entry of a site
        User s;
        const QByteArray small = share(s, 2);
        Uploads *us = s.p->uploads();
        us->privateExempt = false;
        for (int q : {1, 2}) {
            us->maxQueue = q;
            RawDown g;
            QVERIFY(g.connectTo(s.p->node()));
            g.open(small);
            QTRY_VERIFY_WITH_TIMEOUT(g.lastRank() >= 0 || g.errors(Err::Busy) > 0, 5000);
            QCOMPARE(g.errors(Err::Busy), 0);
            FileRequestMsg done;
            done.done = true;
            g.send(Msg::FileRequest, done.encode());
            QTRY_VERIFY_WITH_TIMEOUT(!us->queuedForTests(g.n->id()), 5000);
        }
    }

    // 12.4 (spec 334c62b): hash values a minute per host, per site and over all (here 5, 6, 6): BUSY beyond,
    // the stream stays
    void hashValuesPerMinute()
    {
        Node::setSecondForTests(1000);
        User a;
        const QByteArray root = share(a, 12);
        QVERIFY(!root.isEmpty());
        Uploads *up = a.p->uploads();
        up->privateExempt = false;
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        // [small-612] the counts are per minute of the code's clock: it stands still while they are asked (before, a
        // minute that ended between two asks emptied the count, and "8 > 5" was answered: seen on a Mac). The clock is
        // set 40 ms before the end of a minute first, the worst place for a clock that would run on
        const qint64 minuteLen = 60 * Node::second();
        const qint64 toEnd = minuteLen - Node::now() % minuteLen - 40;
        Node::s_nowShift += toEnd >= 0 ? toEnd : toEnd + minuteLen;   // forward only
        std::optional<Node::Frozen> minute(std::in_place);
        const auto hashes = [&](quint32 count) {
            const int answers = d.of(Msg::HashAnswer), busy = d.errors(Err::Busy);
            HashRequestMsg m;
            m.count = count;
            d.send(Msg::HashRequest, m.encode());
            if (!QTest::qWaitFor([&] { return d.of(Msg::HashAnswer) > answers || d.errors(Err::Busy) > busy; }, 5000)) return -1;
            return d.of(Msg::HashAnswer) > answers ? 1 : 0;
        };
        up->valuesShareFloor = 4;                      // the floor of one full request lowered for the test
        up->valuesPerHost = 5;
        QCOMPARE(hashes(4), 1);
        QCOMPARE(hashes(4), 0);                         // 8 > 5 from the host
        // third audit, H1 (spec d674522): BUSY says when it would fit, at the next minute
        QVERIFY2(d.lastRetry() >= 1 && d.lastRetry() <= 60, qPrintable(QString::number(d.lastRetry())));
        up->valuesPerHost = 1000;
        up->valuesPerSite = 6;
        QCOMPARE(hashes(4), 0);                         // 8 > 6 from the site
        up->valuesPerSite = 1000;
        up->valuesAll = 6;
        QCOMPARE(hashes(4), 0);                         // 8 > 6 over all
        up->valuesAll = 1000;
        QCOMPARE(hashes(4), 1);
        // fifth fix round: a host takes at most a quarter of the overall cap (never below the floor), a site half
        up->valuesAll = 40;                             // a host 10, a site 20 (the floor lowered for the test)
        minute.reset();
        Node::s_nowShift += 60000;                      // a new minute
        minute.emplace();
        QCOMPARE(hashes(8), 1);
        QCOMPARE(hashes(4), 0);                         // 12 > 10 from the host, though 40 over all
        QCOMPARE(hashes(2), 1);
        minute.reset();
        Node::s_nowShift = 0;
    }

    // fourth fix round, 8: the cap over all hosts follows the upload limit: a quarter of it in values of 32 B, at
    // least 8,000 a minute, at most valuesAll
    void hashValuesFollowTheUploadLimit()
    {
        Limits l;
        User a;
        a.limiter = &l;
        a.make();
        a.p->start();
        Uploads *up = a.p->uploads();
        QVERIFY(up);
        QCOMPARE(up->valuesOverall(), qint64(2000000));                 // no limit
        l.up = 200 * 1024;
        QCOMPARE(up->valuesOverall(), qint64(200 * 1024 * 60 / 4 / 32));  // 96,000 a minute
        l.up = 32 * 1024;
        QCOMPARE(up->valuesOverall(), qint64(32000));   // third audit, H1: never below one full request
        l.up = 1024;
        QCOMPARE(up->valuesOverall(), qint64(32000));
        l.up = 100 * 1024 * 1024;
        QCOMPARE(up->valuesOverall(), qint64(2000000));
    }

    // third audit, H1 (12.4, spec d674522): at every upload limit the settings allow, down to the lowest (10 KiB/s),
    // one full HashRequest (32,000 values) from a host is answered within the minute; the repeat within the minute is
    // BUSY with the seconds to the next minute as retry_after; 24 h per node and file likewise (retry_after = when
    // enough of the day's count has left)
    void hashValuesFullRequestAtEveryLimit()
    {
        Node::setSecondForTests(1000);
        Limits l;
        User a;
        a.limiter = &l;
        a.make();
        a.p->start();
        Uploads *up = a.p->uploads();
        QVERIFY(up);
        int k = 0;
        // 10 KiB/s: the lowest upload limit the settings allow (bwlimit::kMinUploadKBs)
        for (const int kbs : {0, 10, 11, 16, 32, 67, 100, 200, 267, 1000}) {
            l.up = kbs * 1024;
            Node::s_nowShift = qint64(++k) * 60000;    // a new minute each
            const QByteArray host = QByteArray("h") + QByteArray::number(k), site = QByteArray("s") + QByteArray::number(k);
            QVERIFY2(up->valuesWaitForTests(host, site, 32000) == 0, qPrintable(QString::number(kbs)));
            const qint64 wait = up->valuesWaitForTests(host, site, 32000);
            if (up->valuesOverall() < 2000000 && up->valuesOverall() / 4 < 64000)
                QVERIFY2(wait >= 1 && wait <= 60, qPrintable(QString("%1: %2").arg(kbs).arg(wait)));
        }
        Node::s_nowShift = 0;
    }

    // third audit, H1 (12.4, spec d674522), and review of 0862668, M-1 (the reviewer's experiment A): after BUSY to a
    // HashRequest the one source waits as told (60 s without retry_after, up to 24 h) and is never given up for "No
    // hash values" meanwhile. The range lacking values goes back to the engine (no fault) and the part is not
    // offered while it waits, the state says why; then it asks again by itself for half as many, and a full answer
    // doubles the count again (parts of 8 blocks here, the final part 4; seconds scaled: 60 s are 6 s)
    void hashBusyWaitsAsTold_data()
    {
        QTest::addColumn<int>("retry");
        QTest::newRow("none (60 s)") << 0;
        QTest::newRow("3") << 3;
        QTest::newRow("59") << 59;
        QTest::newRow("60") << 60;
        QTest::newRow("61") << 61;
        QTest::newRow("2 h") << 7200;
    }
    void hashBusyWaitsAsTold()
    {
        QFETCH(int, retry);
        Node::setSecondForTests(100);
        Ed3kSource::setPartBlocksForTests(8);
        const qint64 n = 12;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp u(content);
        u.hashBusy = 1;
        u.hashRetry = quint32(retry);
        User b;
        b.p->start();
        Client c(b.p->openSource("d", hashesOf(u.root), content.size(), u.source()), content.size());
        c.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
        QElapsedTimer t;
        t.start();
        c.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(u.hashFirsts.size(), 1, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(c.errors, QStringList({RangeSource::rangeNotAvailableError()}), 3000);
        QVERIFY2(c.s->stateText().startsWith("This user is busy sending hash values, asks again in"), qPrintable(c.s->stateText()));
        QCOMPARE(c.s->available(), RangeSource::nothingAvailable(content.size()));   // no block has values yet: none offered while it waits ([ed3k2-604] said as such)
        const qint64 wait = qint64(retry ? retry : 60) * 100;
        if (retry > 3600) {
            QCOMPARE(c.s->stateText(), QString("This user is busy sending hash values, asks again in 120 min"));
            QTest::qWait(7000);                          // past the 60 s after which no values were a fault
            QVERIFY(c.s->state() != RangeSource::Failed);
            QCOMPARE(u.hashFirsts.size(), 1);
            Node::s_nowShift += wait;
        }
        QTRY_VERIFY_WITH_TIMEOUT(u.hashFirsts.size() >= 2 || c.s->state() == RangeSource::Failed, wait + 3000);
        QVERIFY2(c.s->state() != RangeSource::Failed, qPrintable(c.s->stateText()));
        if (retry <= 3600) QVERIFY2(t.elapsed() >= wait - 50, qPrintable(QString::number(t.elapsed())));   // not sooner
        QTRY_VERIFY_WITH_TIMEOUT(c.s->available() != RangeSource::nothingAvailable(content.size()), 3000);
        c.s->request(0, kBlock);
        QTRY_VERIFY_WITH_TIMEOUT(c.done == kBlock, 10000);
        QCOMPARE(u.hashFirsts.mid(0, 4), QList<quint64>({8, 8, 10, 0}));
        QCOMPARE(u.hashCounts.mid(0, 4), QList<quint32>({4, 2, 2, 4}));   // halved, then doubled after a full answer
        Node::s_nowShift = 0;
    }

    // review of 0862668, M-1: a source that says "come back in 2 h" holds up nothing another source can do: its range
    // goes back at once, it offers nothing without values, and the other source brings the values and the block
    void hashBusyLongWaitHoldsNothing()
    {
        Node::setSecondForTests(100);
        const qint64 n = 6;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp u1(content), u2(content);
        u1.hashBusy = 1;
        u1.hashRetry = 7200;
        User b;
        b.p->start();
        const FileHashes h = hashesOf(u1.root);
        Client c1(b.p->openSource("d", h, content.size(), u1.source()), content.size());
        Client c2(b.p->openSource("d", h, content.size(), u2.source()), content.size());
        c1.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c1.ready(), 10000);
        QElapsedTimer t;
        t.start();
        c1.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(c1.errors, QStringList({RangeSource::rangeNotAvailableError()}), 3000);
        QVERIFY2(t.elapsed() < 2000, qPrintable(QString::number(t.elapsed())));
        QCOMPARE(c1.s->available(), RangeSource::nothingAvailable(content.size()));
        c2.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c2.ready(), 10000);
        c2.s->request(0, kBlock);
        QTRY_VERIFY_WITH_TIMEOUT(c2.done == kBlock, 10000);
        QVERIFY(c1.s->state() != RangeSource::Failed);
        QCOMPARE(u1.hashFirsts.size(), 1);              // not asked again before its 2 h
        QTRY_VERIFY_WITH_TIMEOUT(c1.s->available() != RangeSource::nothingAvailable(content.size()), 3000);   // values from the other source: offered
    }

    // third audit, L2: a hash Error (BUSY) that comes after the 30 s give-up is the late answer of that request:
    // the stream and the slot stay
    void lateHashErrorKeepsTheStream()
    {
        Node::setSecondForTests(100);
        const qint64 n = 6;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp u(content);
        u.hashBusy = 1;
        u.hashMode = 3;
        u.hashDelay = 3500;                             // 35 s here
        User b;
        b.p->start();
        Client c(b.p->openSource("d", hashesOf(u.root), content.size(), u.source()), content.size());
        c.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
        c.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(u.hashFirsts.size(), 1, 3000);
        QVERIFY(!u.requests.first().have.has_value()); // third audit, L4: the first FileRequest tells no `have`
        QTest::qWait(4200);                             // the BUSY came at 35 s
        QVERIFY(c.s->state() != RangeSource::Failed);
        QCOMPARE(u.streams.size(), 1);
        QVERIFY(u.streams.last());
    }

    // [ed3k-avail] the ed3k authors' finding 2 on 6.02 (12.4, 12.5): the uploader takes the slot back while a
    // HashRequest is under way, then answers it BUSY. The source stays queued (it was shown Ready, the engine asked it,
    // got "not ready" and dropped it after three times, leaving the uploader's queue)
    void hashBusyWhileQueuedStaysQueued()
    {
        Node::setSecondForTests(100);
        const qint64 n = 6;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp u(content);
        u.hashBusy = 1;
        u.hashMode = 3;
        u.hashDelay = 600;
        User b;
        b.p->start();
        Client c(b.p->openSource("d", hashesOf(u.root), content.size(), u.source()), content.size());
        c.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
        c.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(u.hashFirsts.size(), 1, 3000);
        u.status(u.streams.last(), false, 3, 0);               // the slot taken back: third in the queue
        QTRY_COMPARE_WITH_TIMEOUT(c.s->state(), RangeSource::Queued, 3000);
        QTest::qWait(1200);                                     // the BUSY has come
        QCOMPARE(c.s->state(), RangeSource::Queued);
        QCOMPARE(c.s->stateText(), QString("Remotely Queued (3)"));
        QCOMPARE(u.streams.size(), 1);
        QVERIFY(u.streams.last());
    }
    // [ed3k-avail] the authors' finding 3 (rest of L2): the late BUSY of a HashRequest given up after 30 s, come while
    // the slot was taken back, is not a full queue: the source stays queued on its stream
    void lateHashBusyWhileQueued()
    {
        Node::setSecondForTests(100);
        const qint64 n = 6;
        const QByteArray content = randomBytes(int(n * kBlock));
        FakeUp u(content);
        u.hashBusy = 1;
        u.hashMode = 3;
        u.hashDelay = 3500;                                     // 35 s here
        User b;
        b.p->start();
        Client c(b.p->openSource("d", hashesOf(u.root), content.size(), u.source()), content.size());
        c.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(c.ready(), 10000);
        c.s->request(0, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(u.hashFirsts.size(), 1, 3000);
        QTest::qWait(3200);                                     // given up at 30 s
        u.status(u.streams.last(), false, 2, 0);
        QTest::qWait(1000);                                     // the BUSY came at 35 s
        QCOMPARE(c.s->state(), RangeSource::Queued);
        QCOMPARE(c.s->stateText(), QString("Remotely Queued (2)"));
        QCOMPARE(u.streams.size(), 1);
        QVERIFY(u.streams.last());
    }

    // third audit, M1 (12.3 x 12.5): blocks asked before the 20 s wait began arrive during it and fill the budget of
    // 16; a source with a slot and nothing outstanding for 10 s still asks one block, so no uploader takes its slot
    // (30 s with nothing outstanding) before the hold ends at 45 s. Their example: two partial sources with 8
    // outstanding, or four with 4; a hostile fetcher keeps the hold to 45 s
    void heldBudgetKeepsTheSlots_data()
    {
        QTest::addColumn<int>("sources");
        QTest::addColumn<int>("each");
        QTest::newRow("2 x 8") << 2 << 8;
        QTest::newRow("4 x 4") << 4 << 4;
    }
    void heldBudgetKeepsTheSlots()
    {
        QFETCH(int, sources);
        QFETCH(int, each);
        Node::setSecondForTests(200);                  // 20 s are 4 s, 30 s 6 s, 45 s 9 s
        const qint64 n = 40;                           // the partial sources hold blocks 0 to 31
        const QByteArray content = randomBytes(int(n * kBlock));
        User b;
        b.p->start();
        FakeUp hostile(content);
        hostile.hold = true;
        hostile.hashMode = 1;
        const FileHashes h = hashesOf(hostile.root);
        std::vector<std::unique_ptr<FakeUp>> ups;
        std::vector<std::unique_ptr<Client>> cs;
        for (int i = 0; i < sources; ++i) {
            ups.push_back(std::make_unique<FakeUp>(content));
            ups.back()->have = QByteArray(1, char(0x03));
            ups.back()->hold = true;                    // in flight until the wait began
            ups.back()->takeIdle = true;
            cs.push_back(std::make_unique<Client>(b.p->openSource("d", h, content.size(), ups.back()->source()), content.size()));
            cs.back()->s->open();
            QTRY_VERIFY_WITH_TIMEOUT(cs.back()->ready(), 5000);
            cs.back()->s->request(qint64(i) * each * kBlock, qint64(each) * kBlock);
            QTRY_COMPARE_WITH_TIMEOUT(ups.back()->asked.size(), each, 3000);
        }
        Client chost(b.p->openSource("d", h, content.size(), hostile.source()), content.size());
        chost.s->open();
        QTRY_VERIFY_WITH_TIMEOUT(chost.ready(), 10000);
        chost.s->request(32 * kBlock, kBlock);
        QTRY_COMPARE_WITH_TIMEOUT(hostile.asked, QList<qint64>({n - 1}), 5000);
        QElapsedTimer t;
        t.start();
        QTest::qWait(200);
        for (int i = 0; i < sources; ++i) cs[i]->s->request((16 + 2 * qint64(i)) * kBlock, 2 * kBlock);   // more wanted
        for (auto &u : ups) {                           // the blocks asked before arrive during the wait: held
            u->hold = false;
            u->release();
        }
        for (int i = 0; i < sources; ++i) QTRY_COMPARE_WITH_TIMEOUT(static_cast<Ed3kSource *>(cs[i]->s.get())->heldForTests(), each, 3000);
        while (t.elapsed() < 8600) QTest::qWait(50);    // nearly the 45 s
        for (int i = 0; i < sources; ++i) {
            QCOMPARE(ups[i]->slotsTaken, 0);
            QVERIFY2(ups[i]->asked.size() > each, qPrintable(QString::number(ups[i]->asked.size())));   // went on asking
        }
        cs.clear();
    }

    // 12.2 (spec 334c62b): after the FileStatus taking the slot, a FileRequest that came while that FileStatus was
    // not acknowledged may have crossed it and does not end the barrier; one sent after (here asked by a ping) does
    void barrierAfterTheAck()
    {
        Node::setSecondForTests(1000);                 // the idle rule counts real seconds
        User a;
        const QByteArray root = share(a, 2);
        QVERIFY(!root.isEmpty());
        Uploads *up = a.p->uploads();
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        up->unackedForTests = 1;                       // the answer below reads as come before the ack
        QTRY_VERIFY_WITH_TIMEOUT(d.lastRank() >= 1, 40000);   // 30 s without a range: the slot is taken
        d.send(Msg::FileRequest, FileRequestMsg().encode());
        QTRY_VERIFY_WITH_TIMEOUT(d.pinged(), 5000);    // asked again
        d.send(Msg::FileRequest, FileRequestMsg().encode());
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 5000);   // the barrier ended: the free slot is its own again
    }

    // fourth fix round, 1 (12.2): the turn ends while a Block is going out, so the FileStatus taking the slot waits
    // behind the rest of it. A FileRequest (a `have` update) and a BlockRequest that cross it are sent before it,
    // whatever of the Block was acknowledged: the place is kept, the BlockRequest is not refused, the ping asks again
    void barrierBehindABlock()
    {
        Node::setSecondForTests(1000);
        SlowUp slow;
        slow.chunk = 4 * 1024;                         // a Block of 256 KiB takes 3.2 s
        User a;
        a.limiter = &slow;
        a.make();
        const QByteArray root = share(a, 4);
        QVERIFY(!root.isEmpty());
        Uploads *up = a.p->uploads();
        RawDown d, o[4];                               // 4 slots: d and 3 others hold one, the 4th other waits
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        for (RawDown &x : o) {
            QVERIFY(x.connectTo(a.p->node()));
            x.open(root);
            QTRY_VERIFY_WITH_TIMEOUT(x.lastRank() >= 0, 10000);
        }
        QCOMPARE(o[3].lastRank(), 1);
        d.ask({0});
        QTRY_COMPARE_WITH_TIMEOUT(d.of(Msg::Block), 1, 10000);      // its header came, the payload is going out
        Node::s_nowShift += 2 * 3600000LL;             // the turn is over (an hour held, others wait)
        QTRY_VERIFY_WITH_TIMEOUT(!up->slotForTests(d.n->id()), 3000);
        QTest::qWait(300);                             // what of the Block was written is acknowledged by now
        QCOMPARE(d.lastRank(), 0);                     // the FileStatus taking the slot still waits behind the Block
        FileRequestMsg have;
        have.have = QByteArray(1, char(0));
        d.send(Msg::FileRequest, have.encode());       // both cross that FileStatus
        d.ask({kBlock});
        QTRY_VERIFY_WITH_TIMEOUT(d.lastRank() >= 1, 10000);         // the Block, then the FileStatus
        QTRY_VERIFY_WITH_TIMEOUT(d.pinged(), 5000);    // asked again
        QCOMPARE(d.errors(Err::Denied), 0);
        QVERIFY(up->queuedForTests(d.n->id()));
        QCOMPARE(d.blocks(kBlock), 0);                 // the crossing BlockRequest is not served either
        d.send(Msg::FileRequest, FileRequestMsg().encode());
        QTest::qWait(300);
        QCOMPARE(d.errors(Err::Denied), 0);
        QVERIFY(up->queuedForTests(d.n->id()));
        QCOMPARE(up->markEndsForTests(d.n->id()), 0);  // fifth fix round: the mark's end dropped once acknowledged
        Node::s_nowShift = 0;
    }

    // [timers-615] while the upload limit holds an upload back, it waits on ONE retry, however often it is pumped from
    // outside meanwhile (its stream drained, a message came): one timer, not one more per pump (a user's log, 6.13 on
    // Windows: 134 timers within a minute, and Windows has few precise ones). When the limit lets bytes through again
    // the upload goes on at once; an upload cancelled while its retry waits, or one whose uploader goes, leaves nothing
    void throttledUploadOneRetry()
    {
        Bucket b;
        b.closed = true;
        User a;
        a.limiter = &b;
        a.make();
        const QByteArray root = share(a, 4);
        QVERIFY(!root.isEmpty());
        Uploads *up = a.p->uploads();
        QString id;
        QObject::connect(up, &Uploads::changed, up, [&](const mx::TransferInfo &t) { id = t.id; });
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        d.ask({0});
        QTRY_VERIFY_WITH_TIMEOUT(up->retriesForTests() >= 1, 10000);  // the Block was read, the limit holds it
        QTest::qWait(300);
        const int before = up->retriesForTests();
        for (int i = 0; i < 20; ++i) up->pumpForTests(d.n->id());
        const int afterPumps = up->retriesForTests();
        const int asks = b.asks;
        QTest::qWait(500);
        qInfo("retries pending: %d, after 20 pumps %d, 500 ms later %d; asks of the limiter in those 500 ms: %d", before,
              afterPumps, up->retriesForTests(), b.asks - asks);
        QCOMPARE(before, 1);
        QCOMPARE(afterPumps, 1);
        QCOMPARE(up->retriesForTests(), 1);
        QVERIFY2(b.asks - asks <= 15, qPrintable(QString::number(b.asks - asks)));   // one each 50 ms, not 21
        QCOMPARE(d.payload(), qint64(0));
        QElapsedTimer t;
        t.start();
        b.closed = false;
        QTRY_VERIFY_WITH_TIMEOUT(d.payload() > 0, 5000);
        const qint64 first = t.elapsed();
        QTRY_COMPARE_WITH_TIMEOUT(d.payload(), kBlock, 10000);
        qInfo("open again: first bytes after %lld ms, the block of 256 KiB after %lld ms", (long long)first, (long long)t.elapsed());
        QVERIFY2(first < 1000, qPrintable(QString::number(first)));
        QTRY_COMPARE_WITH_TIMEOUT(up->retriesForTests(), 0, 2000);
        // cancelled while its retry waits: the retry finds no upload and asks nothing
        b.closed = true;
        d.ask({kBlock});
        QTRY_COMPARE_WITH_TIMEOUT(up->retriesForTests(), 1, 10000);
        QVERIFY(!id.isEmpty());
        up->cancel(id);
        QVERIFY(!up->queuedForTests(d.n->id()));
        const int asksAtCancel = b.asks;
        QTRY_COMPARE_WITH_TIMEOUT(up->retriesForTests(), 0, 2000);
        QTest::qWait(200);
        QCOMPARE(b.asks, asksAtCancel);
        // a new upload of the same peer while the limit holds: its own one retry; the uploader goes with it pending
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        d.ask({2 * kBlock});
        QTRY_COMPARE_WITH_TIMEOUT(up->retriesForTests(), 1, 10000);
        for (int i = 0; i < 5; ++i) up->pumpForTests(d.n->id());
        QCOMPARE(up->retriesForTests(), 1);
        a.p.reset();
        QTest::qWait(200);
    }

    // [timers-615] one retry at a time costs no speed: 8 blocks (2 MiB) under a limit of 1 MiB/s take about 2 s
    void throttledUploadKeepsItsSpeed()
    {
        Bucket b;
        b.rate = 1024 * 1024;
        User a;
        a.limiter = &b;
        a.make();
        const QByteArray root = share(a, 8);
        QVERIFY(!root.isEmpty());
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        b.tokens = 0;
        b.lastNs = b.clock.nsecsElapsed();
        const int asks = b.asks;
        QElapsedTimer t;
        t.start();
        d.ask({0, quint64(kBlock), quint64(2 * kBlock), quint64(3 * kBlock), quint64(4 * kBlock), quint64(5 * kBlock),
               quint64(6 * kBlock), quint64(7 * kBlock)});
        QTRY_COMPARE_WITH_TIMEOUT(d.payload(), 8 * kBlock, 30000);
        const double secs = double(t.elapsed()) / 1000;
        const double rate = double(8 * kBlock) / secs;
        qInfo("8 blocks under a limit of 1024 KiB/s: %.3f s, %.0f KiB/s, %d asks of the limiter", secs, rate / 1024, b.asks - asks);
        QVERIFY2(rate >= 0.85 * double(b.rate), qPrintable(QString::number(rate / 1024)));
        QVERIFY2(rate <= 1.15 * double(b.rate), qPrintable(QString::number(rate / 1024)));
    }

    // [rev-timers-615] four slot holders under one limit (the test bucket): each one's share, the total, the asks
    void revThrottledShareBucket()
    {
        Bucket b;
        b.rate = 1024 * 1024;
        const RevRun r = revRun(&b, [&] { return b.asks; }, 4, 4000);
        QCOMPARE(r.got.size(), 4);
        revPrint("bucket 1 MiB/s", r, double(b.rate));
        QVERIFY2(revFair(r), "one upload starves the others");
        QVERIFY2(revFewAsks(r), "the limiter is asked for every few bytes");
        QVERIFY2(double(r.total()) / r.secs >= 0.85 * double(b.rate), "total under the limit");
        QVERIFY2(double(r.total()) / r.secs <= 1.15 * double(b.rate), "total over the limit");
    }

#ifdef MX_REV_CORE_LIMITER
    // [rev-timers-615] the same under the core's own limiter (fair shares per network, trickle while empty)
    void revThrottledShareCore()
    {
        for (int kbs : {1024, 256}) {
            RevCore c;
            c.setLimits(0, kbs * 1024);
            const RevRun r = revRun(&c, [&] { return c.asks; }, 4, 4000);
            QCOMPARE(r.got.size(), 4);
            revPrint(qPrintable(QStringLiteral("core limiter %1 KiB/s").arg(kbs)), r, double(kbs) * 1024);
            QVERIFY2(revFair(r), "one upload starves the others");
            QVERIFY2(revFewAsks(r), "the limiter is asked for every few bytes");
            QVERIFY2(double(r.total()) / r.secs >= 0.8 * kbs * 1024, "total under the limit");
            QVERIFY2(double(r.total()) / r.secs <= 1.2 * kbs * 1024, "total over the limit");
        }
    }

    // [rev-timers-615] one upload under a tight limit for 8 s with no pump from the test: do the limiter's asks per
    // second grow while the limit holds (timers piling up), and what does the upload get
    void revOneUploadAsksOverTime()
    {
        RevCore c;
        c.setLimits(0, 64 * 1024);
        User a;
        a.limiter = &c;
        a.make();
        const QByteArray root = share(a, 16);
        QVERIFY(!root.isEmpty());
        RawDown d;
        QVERIFY(d.connectTo(a.p->node()));
        d.open(root);
        QTRY_COMPARE_WITH_TIMEOUT(d.lastRank(), 0, 10000);
        QList<quint64> offs;
        for (int i = 0; i < 16; ++i) offs << quint64(i) * quint64(kBlock);
        d.ask(offs);
        QStringList line;
        qint64 p0 = d.payload();
        double worst = 0;                                      // all ed3k upload bytes per file byte, the worst 2 s
        int mostAsks = 0;
        const auto cpu = [] { return double(std::clock()) / CLOCKS_PER_SEC; };
        for (int s = 0; s < 4; ++s) {
            const int a0 = c.asks;
            const double c0 = cpu();
            const qint64 w0 = c.total(RateLimiter::Up, Net::Ed3k), x0 = c.exemptTotal(RateLimiter::Up);
            QTest::qWait(2000);
            line << QStringLiteral("%1 asks/s, %2 KiB/s file, %3 KiB/s all ed3k up (%4 KiB/s exempt), cpu %5 s/s")
                        .arg(double(c.asks - a0) / 2, 0, 'f', 0)
                        .arg(double(d.payload() - p0) / 2048, 0, 'f', 1)
                        .arg(double(c.total(RateLimiter::Up, Net::Ed3k) - w0) / 2048, 0, 'f', 1)
                        .arg(double(c.exemptTotal(RateLimiter::Up) - x0) / 2048, 0, 'f', 1)
                        .arg((cpu() - c0) / 2, 0, 'f', 2);
            worst = qMax(worst, double(c.total(RateLimiter::Up, Net::Ed3k) - w0) / double(qMax<qint64>(1, d.payload() - p0)));
            mostAsks = qMax(mostAsks, (c.asks - a0) / 2);
            p0 = d.payload();
        }
        qInfo("one upload under 64 KiB/s, every 2 s: %s", qPrintable(line.join(" | ")));
        // the upload limit is what goes on the wire: tiny packets around a few bytes each would make it many times that
        QVERIFY2(worst <= 1.5, qPrintable(QStringLiteral("%1 bytes up per file byte").arg(worst)));
        QVERIFY2(mostAsks <= 500, qPrintable(QStringLiteral("%1 asks a second").arg(mostAsks)));
    }
#endif

#ifdef MX_REV_CORE_LIMITER
    // [rev-timers-615 r2] four uploads under the core's limiter at 64 KiB/s to 10 MiB/s: shares, the total against the
    // limit, the limiter's asks, cpu, wire per file byte (a window of 3 s, 6 s at 10 MiB/s)
    void revShares4Limits()
    {
        QStringList bad;
        for (int kbs : {64, 256, 1024, 10240}) {
            RevCore c;
            c.setLimits(0, kbs * 1024);
            const RevRun2 r = revRun2(c, 4, kbs >= 10240 ? 160 : 64, 1500, kbs >= 10240 ? 6000 : 3000);
            QCOMPARE(r.got.size(), 4);
            revPrint(qPrintable(QStringLiteral("r2 core %1 KiB/s").arg(kbs)), r, double(kbs) * 1024);
            qInfo("  wire per file byte %.3f", r.wirePerFile);
            const QString at = QStringLiteral(" at %1 KiB/s").arg(kbs);
            if (!revFair(r)) bad << QStringLiteral("one upload starves the others") + at;
            if (!revFewAsks(r)) bad << QStringLiteral("the limiter is asked for every few bytes") + at;
            if (r.wirePerFile > 1.5) bad << QStringLiteral("the wire far over the file data") + at;
            // 10 MiB/s is more than a slow machine sends with no limit at all (under wine 7 to 8 MiB/s): no lower bound there
            if (kbs <= 1024 && double(r.total()) / r.secs < 0.85 * kbs * 1024) bad << QStringLiteral("total under the limit") + at;
            if (double(r.total()) / r.secs > 1.15 * kbs * 1024) bad << QStringLiteral("total over the limit") + at;
        }
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; "))));
    }

    // [rev-timers-615 r2] top speed: one and four uploads with no limit and with 100 MiB/s, and four at 100 MiB/s while
    // another network wants more (the ed3k share is then half the limit; the retry's wait follows the whole limit)
    void revTopSpeed()
    {
        for (int peers : {1, 4}) {
            for (int kbs : {0, 102400, 51200, 20480}) {
                RevCore c;
                c.setLimits(0, kbs * 1024);
                const RevRun2 r = revRun2(c, peers, peers == 1 ? 768 : 256, 300, peers == 1 ? 1200 : 3000);
                QCOMPARE(r.got.size(), peers);
                revPrint(qPrintable(QStringLiteral("r2 top, limit %1 KiB/s").arg(kbs)), r, double(kbs) * 1024);
                qInfo("  wire per file byte %.3f", r.wirePerFile);
            }
        }
        RevCore c;
        c.setLimits(0, 102400 * 1024);
        QTimer other;   // Gnutella asks for more than it gets, all the time: hungry
        QObject::connect(&other, &QTimer::timeout, &other, [&] { (void)c.acquireFor(RateLimiter::Up, Net::Gnutella, 8 << 20); });
        other.start(5);
        const RevRun2 r = revRun2(c, 4, 256, 1000, 3000);
        revPrint("r2 100 MiB/s, Gnutella hungry", r, double(102400) * 1024 / 2);
        qInfo("  wire per file byte %.3f", r.wirePerFile);
    }
#endif

    // [rev-timers-615] Qt's coarse single shots on this machine: how early and how late they come. For the download's
    // per-source pause: the old interval (pause + 1) made coarse, and the new one (pause + pause/16 + 1); a firing
    // before `pause` has passed is a stall there (schedule() skips the source, nothing wakes it). For the hole punch
    // and the throttles: how late a 25 to 300 ms coarse timer comes
    void revCoarseEarly()
    {
        struct R { int pause; int interval; Qt::TimerType type; qint64 minNs = LLONG_MAX, maxNs = 0; int early = 0, n = 0; };
        QList<R> rs;
        for (int pause : {250, 500, 1000, 2000, 4000, 8000, 10000}) {
            rs << R{pause, pause + 1, Qt::CoarseTimer};
            rs << R{pause, pause + pause / 16 + 1, Qt::CoarseTimer};
        }
        for (int iv : {25, 50, 100, 200, 300}) {
            rs << R{iv, iv, Qt::CoarseTimer};
            rs << R{iv, iv, Qt::PreciseTimer};
        }
        QElapsedTimer clock;
        clock.start();
        int pending = 0;
        QObject ctx;
        for (int k = 0; k < 60; ++k) {
            // started at spread moments, so the rounding to the coarse grid meets every phase
            QTimer::singleShot(k * 17 % 251, Qt::PreciseTimer, &ctx, [&] {
                for (R &r : rs) {
                    ++pending;
                    const qint64 at = clock.nsecsElapsed();
                    QTimer::singleShot(r.interval, r.type, &ctx, [&, at, p = &r] {
                        const qint64 took = clock.nsecsElapsed() - at;
                        p->minNs = qMin(p->minNs, took);
                        p->maxNs = qMax(p->maxNs, took);
                        p->early += took < qint64(p->pause) * 1000000;
                        ++p->n;
                        --pending;
                    });
                }
            });
        }
        QTest::qWait(300);
        QTRY_COMPARE_WITH_TIMEOUT(pending, 0, 20000);
        int widenedEarly = 0;
        for (const R &r : rs) {
            qInfo("%s %5d ms (for %5d): %2d fired, earliest %+.2f ms, latest %+.2f ms against the interval; before %d ms: %d",
                  r.type == Qt::CoarseTimer ? "coarse " : "precise", r.interval, r.pause, r.n,
                  double(r.minNs) / 1e6 - r.interval, double(r.maxNs) / 1e6 - r.interval, r.pause, r.early);
            if (r.type == Qt::CoarseTimer && r.interval > r.pause + 1) widenedEarly += r.early;
        }
        QCOMPARE(widenedEarly, 0);
    }
};

QTEST_GUILESS_MAIN(TstEd3kQueue)
#include "tst_ed3k_queue.moc"

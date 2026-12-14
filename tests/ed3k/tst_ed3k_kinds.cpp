// SPDX-License-Identifier: GPL-3.0-or-later
// ed3k: the record kinds a storing node keeps beside SOURCE and KEYWORD (Protocol.md 10.3 "Every ROUTER stores
// every record kind of version 1"): NOTE and the kinds of the extensions, their checks, limits, order and answers;
// unit tests on the store, and a router over QUIC. Records, keys and addresses are generated or the samples of
// tests/vectors-v1.md; addresses of publishers are from the documentation range 2001:db8::/32 (site = the /48,
// host = the /64), loopback for the router.
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_kinds.h"
#include "ed3k_test_util.h"

namespace {

constexpr qint64 T = 1791849600;                       // the sample time of the vectors, 2026-10-13, day 20739
constexpr qint64 kH = 3600, kD = 24 * kH;

QByteArray hx(const char *h) { return QByteArray::fromHex(h); }
std::shared_ptr<Identity> sampleKey() { return Identity::fromSeed(hx("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")); }
std::shared_ptr<Identity> secondKey() { return Identity::fromSeed(hx("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb")); }

// site s is the /48, host h the /64 in it
Endpoint at(int s, int h = 1) { return Endpoint::parse(QString("[2001:db8:%1:%2::1]:4680").arg(s, 0, 16).arg(h, 0, 16)); }

QByteArray be64(quint64 v)
{
    QByteArray b(8, 0);
    qToBigEndian(v, b.data());
    return b;
}

SignedMsg sign(const Identity &who, Kind kind, const QByteArray &target, const QByteArray &body)
{
    SignedMsg s;
    s.body = body;
    s.sigs = {{1, who.sign(signedInput(kind, target, body))}};
    return s;
}

QByteArray noteBody(qint64 expires, quint64 rating = 3, const QString &text = "fine", const QString &nick = {})
{
    PbWriter n;
    n.num(1, rating);
    n.str(2, text);
    n.str(3, nick);
    return recordBody(quint64(expires), 3, n.out);
}

QByteArray setHead(const QByteArray &key, const QByteArray &id) { return H("ed3k v1 set head", key + id, 16); }
QByteArray hiddenBase(const QByteArray &key) { return H("ed3k v1 hidden head", key, 16); }
QByteArray hiddenTarget(const QByteArray &key, qint64 day) { return H("ed3k v1 hidden head target", hiddenBase(key) + be64(quint64(day)), 16); }
QByteArray aliasTarget(const QByteArray &scheme, const QByteArray &id) { return H("ed3k v1 alias", char(scheme.size()) + scheme + id, 16); }
QByteArray nameTarget(const QByteArray &zone, const QByteArray &label) { return H("ed3k v1 name", zone + label, 16); }
QByteArray claimTarget(const QByteArray &name) { return H("ed3k v1 name claim", name, 16); }

QByteArray headBody(const QByteArray &id, quint64 seq, const QByteArray &root, qint64 expires, const QString &name = {})
{
    HeadRec h;
    h.id = id;
    h.seq = seq;
    h.root = root;
    h.size = 100;
    h.name = name;
    return recordBody(quint64(expires), 4, h.encode());
}

// a joint head (multi-author-set.md 1.3) of a set of `owner`, the grant naming `keys`, cosigned by `by`
struct Joint {
    GrantRec g;
    HeadRec h;
    QList<int> by;
    QByteArray grantSig;                               // empty: signed by the owner
};
SignedMsg jointHead(const Identity &owner, const QList<std::shared_ptr<Identity>> &keys, Joint j, const Identity &recordSigner,
                    qint64 expires, const QByteArray &target)
{
    for (const auto &k : keys) j.g.keys << k->publicKey();
    SignedGrantRec sg;
    sg.body = j.g.encode();
    sg.key = owner.publicKey();
    sg.sigs = {{1, j.grantSig.isEmpty() ? owner.sign(QByteArray("ed3k v1 set grant") + sg.body) : j.grantSig}};
    JointRec r;
    r.head = j.h.encode();
    r.grant = sg;
    const QByteArray in = QByteArray("ed3k v1 joint head") + target + be64(j.g.number) + r.head;
    for (int i : std::as_const(j.by)) r.cosigs << CoSigRec{quint64(i), {{1, keys[i]->sign(in)}}};
    return sign(recordSigner, Kind::Head, target, recordBody(quint64(expires), 8, r.encode()));
}

QByteArray nameBody(const QByteArray &zone, const QString &label, quint64 seq, qint64 expires, const QStringList &links = {"ed3k:set?id=x"},
                    const std::optional<DelegationRec> &d = {}, const QByteArray &sub = {})
{
    NameRec n;
    n.zone = zone;
    n.label = label;
    n.seq = seq;
    n.links = links;
    n.sub = sub;
    n.delegation = d;
    return recordBody(quint64(expires), 12, n.encode());
}

DelegationRec delegation(const Identity &root, const QByteArray &key, quint64 issued, quint64 expires, quint64 scope = 1)
{
    DelegationRec d;
    d.key = key;
    d.issued = issued;
    d.expires = expires;
    d.scope = scope;
    d.sigs = {{1, root.sign(QByteArray("ed3k v1 delegation") + root.publicKey() + key + be64(issued) + be64(expires) + be64(scope))}};
    return d;
}

QByteArray aliasBody(const QByteArray &scheme, const QByteArray &id, const QByteArray &root, qint64 expires)
{
    AliasRec a;
    a.scheme = QString::fromUtf8(scheme);
    a.id = id;
    a.root = root;
    a.size = 16;
    return recordBody(quint64(expires), 11, a.encode());
}

QByteArray claimBody(const QByteArray &name, const QByteArray &zone, qint64 expires)
{
    ClaimRec c;
    c.name = QString::fromUtf8(name);
    c.zone = zone;
    return recordBody(quint64(expires), 13, c.encode());
}

QByteArray memberBody(const QByteArray &set, qint64 expires, const QString &name = "season.set")
{
    SetRefRec r;
    r.set = set;
    r.size = 1000;
    r.name = name;
    return recordBody(quint64(expires), 5, r.encode());
}

QByteArray gatesBody(qint64 expires, quint64 issued, const QList<GateRec> &gates)
{
    GatesRec g;
    g.issued = issued;
    g.gates = gates;
    return recordBody(quint64(expires), 10, g.encode());
}

// a publisher: a key and its node ID, as a connection gives them
struct Pub {
    std::shared_ptr<Identity> id = Identity::generate();
    KindStore::From from(const Endpoint &ep) const { return {id->nodeId(), id->publicKey(), ep}; }
};


SignedMsg proxyAd(const Identity &who, const QByteArray &host, qint64 expires, const QByteArray &target)
{
    ProxyAdRec p;
    p.host = QString::fromUtf8(host);
    p.floor = 10;
    return sign(who, Kind::Proxy, target, recordBody(quint64(expires), 14, p.encode()));
}

// the router of tst_ed3k_router: in the test network a loopback address is open
struct Router {
    std::unique_ptr<Node> n;
    Contact contact;
    explicit Router(const QSet<int> &decline = {})
    {
        Node::Options o;
        o.network = kNet;
        o.agent = "router";
        o.router = true;
        o.storeNeedsContacts = 1;
        o.declineKinds = decline;
        n = std::make_unique<Node>(Identity::generate(), o);
        auto *s = new QUdpSocket;
        if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
        n->start(s);
        contact = {n->id(), n->adopted()};
    }
};

std::unique_ptr<Node> leaf(const std::shared_ptr<Identity> &id)
{
    Node::Options o;
    o.network = kNet;
    o.storeNeedsContacts = 1;
    auto n = std::make_unique<Node>(id, o);
    auto *s = new QUdpSocket;
    if (!s->bind(QHostAddress::LocalHost, 0)) qFatal("no port");
    n->start(s);
    return n;
}

QPointer<QuicConn> connectTo(Node *from, const Contact &to)
{
    QPointer<QuicConn> c;
    from->reach(PeerAddr{to.id, to.ep, {}}, [&](QuicConn *x) { c = x; });
    for (int i = 0; i < 400 && !(c && from->session(c) && from->session(c)->helloDone); ++i) QTest::qWait(25);
    return c;
}

// one KadRequest; 0 and the answer, or the type of what came instead
int ask(Node *from, QuicConn *to, const KadRequestMsg &m, KadAnswerMsg *out)
{
    int type = 0;
    QByteArray body;
    bool done = false;
    from->request(to, Msg::KadRequest, m.encode(), 5000, [&](int t, const QByteArray &b) { type = t; body = b; done = true; });
    for (int i = 0; i < 200 && !done; ++i) QTest::qWait(25);
    *out = KadAnswerMsg();
    return type == int(Msg::KadAnswer) && out->parse(body) ? 0 : type;
}

} // namespace

class TstEd3kKinds : public QObject {
    Q_OBJECT
private slots:
    // the new fields of Store and KadAnswer (proto/ed3k.proto) both ways; a present optional field is written even
    // at its default (Protocol.md 0): ServiceAd.price = 0, Sealed.epoch = 0
    // 10.7 (spec 334c62b): the size limit of a signed record holds for its bytes on the wire too, `key` not
    // counted: unknown fields and long varints count
    void signedSizeOnTheWire()
    {
        SignedMsg x;
        x.body = QByteArray(900, 'b');
        x.sigs = {{1, QByteArray(64, 'x')}};
        const int canonical = signedSize(x);
        PbWriter w;
        w.bytes(1, x.body);
        w.num(2, 7);                                   // key: not counted
        PbWriter sig;
        sig.num(1, 1);
        sig.bytes(2, QByteArray(64, 'x'));
        PbWriter plain = w;
        plain.bytes(3, sig.out);
        SignedMsg y;
        QVERIFY(y.parse(plain.out));
        QCOMPARE(signedSize(y), canonical);
        plain.bytes(9, QByteArray(200, 'u'));          // an unknown field
        SignedMsg z;
        QVERIFY(z.parse(plain.out));
        QCOMPARE(z.encode(false).size(), canonical);  // written again it is gone
        QCOMPARE(signedSize(z), canonical + 203);
        QVERIFY(signedSize(z) > 1024 && canonical <= 1024);
    }

    void wireFields()
    {
        StoreMsg s;
        SignedMsg x;
        x.body = "b";
        x.sigs = {{1, QByteArray(64, 'x')}};
        s.head = x;
        s.members = {x, x};
        s.sealed = QByteArray();
        s.anon = x;
        s.aliases = {x};
        s.names = {x, x, x};
        s.mail = {QByteArray(1024, 'm')};
        s.proxy = x;
        s.service = x;
        s.signer = QByteArray(32, 's');
        StoreMsg r;
        QVERIFY(r.parse(s.encode()));
        QVERIFY(r.head && r.anon && r.proxy && r.service && r.sealed);
        QCOMPARE(r.sealed->size(), 0);                 // present though empty: a record
        QCOMPARE(r.members.size(), 2);
        QCOMPARE(r.aliases.size(), 1);
        QCOMPARE(r.names.size(), 3);
        QCOMPARE(r.mail.size(), 1);
        QCOMPARE(r.records, 1 + 2 + 1 + 1 + 1 + 3 + 1); // head, members, sealed, anon, aliases, names, mail
        KadAnswerMsg a;
        a.sites = {3, 0, 255};
        a.sets = {x};
        a.friends = {QByteArray(384, 'f')};
        a.anon = QByteArray(32, 'n');
        a.gate = x;
        a.aliases = {x, x};
        a.names = {x};
        a.mail = {QByteArray(1024, 'm')};
        a.mailEpoch = 0x0102030405060708ull;
        a.proxies = {x};
        a.services = {x, x};
        KadAnswerMsg b;
        QVERIFY(b.parse(a.encode()));
        QCOMPARE(b.sites, a.sites);
        QCOMPARE(b.sets.size(), 1);
        QCOMPARE(b.friends, a.friends);
        QCOMPARE(b.anon, a.anon);
        QVERIFY(b.gate);
        QCOMPARE(b.aliases.size(), 2);
        QCOMPARE(b.names.size(), 1);
        QCOMPARE(b.mail, a.mail);
        QCOMPARE(b.mailEpoch, a.mailEpoch);
        QCOMPARE(b.proxies.size(), 1);
        QCOMPARE(b.services.size(), 2);
        a.anon = QByteArray(17, 'n');                  // n x 16 B
        QVERIFY(!b.parse(a.encode()));
        ServiceAdRec ad;
        ad.price = 0;
        ServiceAdRec back;
        QVERIFY(back.parse(ad.encode()));
        QVERIFY(back.price && *back.price == 0);
        SealedRec sealed;
        sealed.epoch = 0;
        QCOMPARE(sealed.encode().toHex(), QByteArray("1800"));
    }

    // 10.7 and 10.8: a NOTE: content, sizes, expires within 7 days and an hour, signature, size of the Signed, newer
    void noteChecks()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        int bad = 0;
        rs.badSignature = [&](const QByteArray &) { ++bad; };
        const QByteArray target = randomBytes(16);
        const auto id = Identity::generate(), other = Identity::generate();
        const auto put = [&](const QByteArray &body, const Identity *by = nullptr) {
            return k.putSigned(Kind::Note, target, sign(by ? *by : *id, Kind::Note, target, body), id->publicKey(), at(1), T);
        };
        QCOMPARE(put(noteBody(T)), Rejected);                         // not later than now
        QCOMPARE(put(noteBody(T + 7 * kD + kH + 1)), Rejected);       // beyond 7 days and an hour
        QCOMPARE(put(noteBody(T + kH, 6)), Rejected);                 // rating 0 to 5
        QCOMPARE(put(noteBody(T + kH, quint64(1) << 32 | 1)), Rejected);   // as sent, not cut to 32 bits
        QCOMPARE(put(noteBody(T + kH, 5, QString(513, 'a'))), Rejected);
        QCOMPARE(put(noteBody(T + kH, 5, "x", QString(65, 'n'))), Rejected);
        PbWriter both;                                                // a file beside the note
        both.num(1, quint64(T + kH));
        both.alwaysBytes(2, QByteArray());
        both.alwaysBytes(3, QByteArray());
        QCOMPARE(put(both.out), Rejected);
        QCOMPARE(put(recordBody(quint64(T + kH), 4, QByteArray())), Rejected);   // no note
        PbWriter big;                                                 // an extension field is allowed, 1 KiB is not passed
        big.num(1, quint64(T + kH));
        big.alwaysBytes(3, QByteArray());
        big.alwaysBytes(20, QByteArray(1000, 'x'));
        QCOMPARE(put(big.out), Rejected);
        QCOMPARE(rs.verified(), 0);                                   // none of these cost a signature check
        QCOMPARE(put(noteBody(T + kH), other.get()), Rejected);       // signed by another key
        QCOMPARE(bad, 1);
        PbWriter ext;
        ext.num(1, quint64(T + kH));
        ext.alwaysBytes(3, QByteArray());
        ext.alwaysBytes(20, QByteArray(100, 'x'));
        QCOMPARE(put(ext.out), Stored);
        QCOMPARE(put(noteBody(T + kH)), Older);                       // the same expires: not newer
        const int checks = rs.verified();
        QCOMPARE(put(noteBody(T + 7 * kD + kH, 5, "renewed")), Stored);   // 7 days and an hour: within (7-day switch)
        QCOMPARE(rs.verified(), checks + 1);
        QCOMPARE(k.held(Kind::Note, target), 1);
        KadAnswerMsg a;
        k.find(Kind::Note, target, 0, &a, T);
        QCOMPARE(a.notes.size(), 1);
        QCOMPARE(a.keys, QList<QByteArray>{id->publicKey()});
        QCOMPARE(a.notes[0].key, 0u);
        QVERIFY(a.notes[0].body.contains("renewed"));
        k.expire(T + 7 * kD + kH);                                    // deleted at expires
        QCOMPARE(k.held(Kind::Note, target), 0);
        QCOMPARE(rs.records(), 0);
        QCOMPARE(rs.bytes(), qint64(0));
    }

    // 10.8, ip-diversity 2.4: notes per target: 4 a host and 8 a site (REJECTED, before the target), 64 (FULL, spill),
    // a held one renewed while full; OLDER before the address limits; paging by H(page, salt || publisher key)
    void noteLimits()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray target = randomBytes(16);
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 80; ++i) ids << Identity::generate();
        const auto put = [&](int who, const Endpoint &from, qint64 expires = T + kH) {
            return k.putSigned(Kind::Note, target, sign(*ids[who], Kind::Note, target, noteBody(expires)), ids[who]->publicKey(), from, T);
        };
        for (int i = 0; i < 4; ++i) QCOMPARE(put(i, at(1, 1)), Stored);
        QCOMPARE(put(4, at(1, 1)), Rejected);                         // a fifth from one host
        QCOMPARE(put(0, at(1, 1)), Older);                            // not newer: OLDER, also at the host's limit
        QCOMPARE(put(0, at(1, 1), T + 2 * kH), Stored);                // a renewal from its host
        for (int i = 4; i < 8; ++i) QCOMPARE(put(i, at(1, 2)), Stored);
        QCOMPARE(put(8, at(1, 3)), Rejected);                         // a ninth from one site
        for (int i = 8; i < 64; ++i) QCOMPARE(put(i, at(10 + i)), Stored);
        QVERIFY(!k.spill(target, int(Kind::Note), T));
        QCOMPARE(put(64, at(100)), Full);                              // the 65th publisher
        QVERIFY(k.spill(target, int(Kind::Note), T));
        QVERIFY(!k.spill(target, int(Kind::Member), T));               // per kind
        QVERIFY(!rs.spill(target, int(Kind::Source), T));
        // within the kind's record lifetime (10.8, 7 days for NOTE), not only the hour of the record answered FULL
        QVERIFY(rs.spill(target, int(Kind::Note), T + 3 * kD));
        QVERIFY(!rs.spill(target, int(Kind::Note), T + 7 * kD));
        QCOMPARE(put(65, at(1, 1)), Rejected);                         // over a host limit at a full target: REJECTED
        QCOMPARE(put(20, at(30), T + 3 * kH), Stored);                 // a held one renewed while full
        // paging: 100 an answer (here 64), by H(page, salt || publisher key)
        const QByteArray salt = randomBytes(32);
        rs.setPageSaltForTests(salt);
        KadAnswerMsg a;
        k.find(Kind::Note, target, 0, &a, T);
        QCOMPARE(a.notes.size(), 64);
        QVERIFY(!a.more);
        QList<QByteArray> want;
        for (int i = 0; i < 64; ++i) want << H("ed3k v1 page", salt + ids[i]->publicKey(), 16) + ids[i]->publicKey();
        std::sort(want.begin(), want.end());
        for (int i = 0; i < 64; ++i) QCOMPARE(a.keys[int(a.notes[i].key)], want[i].mid(16));
        KadAnswerMsg b;
        k.find(Kind::Note, target, 60, &b, T);
        QCOMPARE(b.notes.size(), 4);
        QCOMPARE(b.keys[int(b.notes[0].key)], want[60].mid(16));
    }

    // 10.3 "Paging": 100 notes an answer, `more`, `offset`
    void notePages()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        k.notesPerTarget = 200;
        const QByteArray target = randomBytes(16);
        for (int i = 0; i < 150; ++i) {
            const auto id = Identity::generate();
            QCOMPARE(k.putSigned(Kind::Note, target, sign(*id, Kind::Note, target, noteBody(T + kH)), id->publicKey(), at(i), T), Stored);
        }
        KadAnswerMsg a, b;
        k.find(Kind::Note, target, 0, &a, T);
        QCOMPARE(a.notes.size(), 100);
        QVERIFY(a.more);
        k.find(Kind::Note, target, 100, &b, T);
        QCOMPARE(b.notes.size(), 50);
        QVERIFY(!b.more);
    }

    // 11 and 10.3: the hooks around each signature check; what is OLDER or over a limit costs none; the limits over
    // all targets and kinds per host and site are shared with SOURCE; records and bytes in all: BUSY
    void sharedAccounting()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        bool allow = false;
        rs.mayVerify = [&](const QByteArray &) { return allow; };
        const QByteArray target = randomBytes(16);
        const auto id = Identity::generate();
        const auto put = [&](const Endpoint &from, qint64 expires = T + kH) {
            return k.putSigned(Kind::Note, target, sign(*id, Kind::Note, target, noteBody(expires)), id->publicKey(), from, T);
        };
        QCOMPARE(put(at(1)), BusyResult);                              // no check allowed: BUSY, the publisher tries again
        QCOMPARE(rs.verified(), 0);
        allow = true;
        QCOMPARE(put(at(1)), Stored);
        QCOMPARE(rs.verified(), 1);
        QCOMPARE(rs.records(), 1);
        const qint64 one = rs.bytes();
        QVERIFY(one > 0);
        // a host holding maxPerHost records over all targets and kinds: a further one REJECTED
        rs.maxPerHost = 2;
        QCOMPARE(rs.putSource(randomBytes(16), randomBytes(16), PeerRec(), {}, at(2), T), Stored);
        QCOMPARE(rs.putSource(randomBytes(16), randomBytes(16), PeerRec(), {}, at(2), T), Stored);
        const auto other = Identity::generate();
        QCOMPARE(k.putSigned(Kind::Note, target, sign(*other, Kind::Note, target, noteBody(T + kH)), other->publicKey(), at(2), T), Rejected);
        QCOMPARE(rs.verified(), 1);
        // and the other way: notes count for a SOURCE store of the host
        rs.maxPerHost = 1;
        QCOMPARE(rs.putSource(randomBytes(16), randomBytes(16), PeerRec(), {}, at(1), T), Rejected);
        rs.maxPerHost = 20000;
        rs.maxPerSite = 1;
        QCOMPARE(k.putSigned(Kind::Note, target, sign(*other, Kind::Note, target, noteBody(T + kH)), other->publicKey(), at(1, 2), T), Rejected);
        rs.maxPerSite = 50000;
        // the store as a whole: records, then bytes
        rs.maxRecords = rs.records();
        QCOMPARE(k.putSigned(Kind::Note, target, sign(*other, Kind::Note, target, noteBody(T + kH)), other->publicKey(), at(5), T), BusyResult);
        QCOMPARE(put(at(1), T + 2 * kH), Stored);                      // a renewal adds no record
        rs.maxRecords = 1000000;
        rs.maxBytes = rs.bytes() + 100;
        QCOMPARE(k.putSigned(Kind::Note, target, sign(*other, Kind::Note, target, noteBody(T + kH)), other->publicKey(), at(5), T), BusyResult);
        QCOMPARE(rs.verified(), 2);
        rs.maxBytes = qint64(1) << 30;
        rs.expire(T + 6 * kH);
        QCOMPARE(rs.records(), 0);
        QCOMPARE(rs.bytes(), qint64(0));
    }

    // file-set.md 5.2: a HEAD: content, sizes, the target of the signing key, one per target in the order seq, lower
    // root, later expires; a follower stores it again with signer
    void headChecks()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const auto author = sampleKey();
        const QByteArray id = "sid1", target = setHead(author->publicKey(), id);
        QCOMPARE(target.toHex(), QByteArray("db35cab4ac16050fa47f13fbcc4fe600"));   // vectors-v1.md, record targets
        const QByteArray r1(32, '\x10'), r2(32, '\x20');
        const auto put = [&](const QByteArray &body, const Endpoint &from = at(1), const QByteArray &tgt = {}) {
            const QByteArray to = tgt.isEmpty() ? target : tgt;
            return k.putSigned(Kind::Head, to, sign(*author, Kind::Head, to, body), author->publicKey(), from, T);
        };
        QCOMPARE(put(headBody(id, 1, r1, T + kH), at(1), randomBytes(16)), Rejected);   // another target
        QCOMPARE(put(headBody("", 1, r1, T + kH), at(1), setHead(author->publicKey(), "")), Rejected);
        QCOMPARE(put(headBody(QByteArray(33, 'i'), 1, r1, T + kH), at(1), setHead(author->publicKey(), QByteArray(33, 'i'))), Rejected);
        QCOMPARE(put(headBody(id, 1, QByteArray(31, 'r'), T + kH)), Rejected);
        QCOMPARE(put(headBody(id, 1, r1, T + kH, QString(256, 'n'))), Rejected);
        QCOMPARE(put(headBody(id, 1, r1, T + 7 * kD + kH + 1)), Rejected);
        PbWriter two;                                                 // head and joint: nothing else
        two.num(1, quint64(T + kH));
        HeadRec h;
        h.id = id;
        h.root = r1;
        two.alwaysBytes(4, h.encode());
        two.alwaysBytes(8, QByteArray());
        QCOMPARE(put(two.out), Rejected);
        PbWriter extra;                                               // no unknown field either
        extra.num(1, quint64(T + kH));
        extra.alwaysBytes(4, h.encode());
        extra.alwaysBytes(30, "x");
        QCOMPARE(put(extra.out), Rejected);
        QCOMPARE(rs.verified(), 0);
        QCOMPARE(put(headBody(id, 2, r2, T + kH)), Stored);
        QCOMPARE(put(headBody(id, 1, r1, T + 2 * kH)), Older);       // lower seq
        QCOMPARE(put(headBody(id, 2, QByteArray(32, '\x30'), T + 2 * kH)), Older);   // same seq, higher root
        QCOMPARE(put(headBody(id, 2, r2, T + kH)), Older);           // the same again
        QCOMPARE(put(headBody(id, 2, r1, T + kH)), Stored);          // same seq, lower root
        QCOMPARE(put(headBody(id, 2, r1, T + 2 * kH)), Stored);      // the same, later expires
        QCOMPARE(put(headBody(id, 3, r2, T + kH)), Stored);          // higher seq
        // a follower re-stores it under signer, from its own address; an older copy never replaces it
        const SignedMsg held = sign(*author, Kind::Head, target, headBody(id, 3, r2, T + 5 * kH));
        QCOMPARE(k.putSigned(Kind::Head, target, held, author->publicKey(), at(7), T, true), Stored);
        QCOMPARE(k.putSigned(Kind::Head, target, sign(*author, Kind::Head, target, headBody(id, 2, r1, T + 6 * kH)), author->publicKey(), at(7), T, true), Older);
        // only the author: a record signed by another key under signer gives another target
        const auto other = secondKey();
        QCOMPARE(k.putSigned(Kind::Head, target, sign(*other, Kind::Head, target, headBody(id, 9, r1, T + kH)), other->publicKey(), at(8), T, true), Rejected);
        QCOMPARE(k.held(Kind::Head, target), 1);
        KadAnswerMsg a;
        k.find(Kind::Head, target, 0, &a, T);
        QCOMPARE(a.sets.size(), 1);
        QCOMPARE(a.sets[0].body, held.body);
        QCOMPARE(a.keys, QList<QByteArray>{author->publicKey()});
        KadAnswerMsg none;
        k.find(Kind::Head, target, 1, &none, T);
        QVERIFY(none.sets.isEmpty());
    }

    // fourth fix round, 3 (10.7): for every kind, a direct Store of a record matching one held from a Store with
    // signer (same publisher, equal `expires` or equal bytes) is STORED: the held record stays and takes this Store's
    // site, so the third party's site no longer holds it. Here HEAD (one a target) and NOTE (one a publisher)
    void corroborationEveryKind()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const auto author = sampleKey();
        const QByteArray id = "sid1", target = setHead(author->publicKey(), id), r1(32, '\x10');
        const SignedMsg head = sign(*author, Kind::Head, target, headBody(id, 3, r1, T + 5 * kH));
        QCOMPARE(k.putSigned(Kind::Head, target, head, author->publicKey(), at(7), T, true), Stored);
        QCOMPARE(k.siteForTests(Kind::Head, target), groupKey(at(7), Group::Site));
        QCOMPARE(k.putSigned(Kind::Head, target, head, author->publicKey(), at(9), T), Stored);   // the same bytes
        QCOMPARE(k.siteForTests(Kind::Head, target), groupKey(at(9), Group::Site));
        QCOMPARE(k.putSigned(Kind::Head, target, head, author->publicKey(), at(9), T), Older);    // once
        // third audit, N7 (10.7, spec d674522): for a kind with its own order equal bytes only; an equal `expires`
        // with other bytes (a lower seq) corroborates nothing
        const SignedMsg head2 = sign(*author, Kind::Head, target, headBody(id, 4, r1, T + 6 * kH));
        QCOMPARE(k.putSigned(Kind::Head, target, head2, author->publicKey(), at(7), T, true), Stored);
        QCOMPARE(k.putSigned(Kind::Head, target, sign(*author, Kind::Head, target, headBody(id, 2, r1, T + 6 * kH)), author->publicKey(), at(11), T), Older);
        QCOMPARE(k.siteForTests(Kind::Head, target), groupKey(at(7), Group::Site));
        const QByteArray note = randomBytes(16);
        const auto noteOf = [&](quint64 rating) { return sign(*author, Kind::Note, note, noteBody(T + kH, rating)); };
        QCOMPARE(k.putSigned(Kind::Note, note, noteOf(3), author->publicKey(), at(7), T, true), Stored);
        // another body of an equal `expires`: STORED, the held one stays, with this Store's site
        QCOMPARE(k.putSigned(Kind::Note, note, noteOf(5), author->publicKey(), at(9), T), Stored);
        QCOMPARE(k.siteForTests(Kind::Note, note, author->publicKey()), groupKey(at(9), Group::Site));
        KadAnswerMsg a;
        k.find(Kind::Note, note, 0, &a, T);
        QCOMPARE(a.notes.size(), 1);
        QCOMPARE(a.notes[0].body, noteOf(3).body);
        // a Store with signer corroborates nothing
        QCOMPARE(k.putSigned(Kind::Note, note, noteOf(3), author->publicKey(), at(11), T, true), Older);
    }

    // multi-author-set.md 1.3 with the vectors: grant, its signature and the two cosignatures of the joint head
    void jointHeadVectors()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const auto owner = sampleKey(), second = secondKey();
        const QByteArray target = hx("db35cab4ac16050fa47f13fbcc4fe600");
        JointRec j;
        j.head = hx("0a047369643110011a20cc00b477856526c4719b767a8293c756169349fe438121d64ba9bc472378cf8a20bc03");
        SignedGrantRec g;
        g.body = hx("0a047369643110011a20d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a1a203d4017c3"
                    "e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c2002");
        g.key = owner->publicKey();
        g.sigs = {{1, hx("97479f5ed38efb3beddd796db271a70578d9ef9dbb4ba7844afec30b407983f8"
                         "7d8a68dc8cec622e3db2409d9cfb18abd80ae7de66be93db7923c5c2e5548e0c")}};
        j.grant = g;
        const CoSigRec c0{0, {{1, hx("4a4e9b0c443aa2f03e1daed4208c68f73d94e92d2576ec7eb5203050da29db22"
                                     "5436554507b59457a0ccb3435d7c9f27b0d8ff98f014c295e910b161d90dd00b")}}};
        const CoSigRec c1{1, {{1, hx("7c0c91a92a83ac987efe487611e2ab36d48a4b44b383cb454a745121ce4536c3"
                                     "4d40ae67b167a7f22bf54c0c8787000d1405ec002c3a12f1c7a84f3e6e5f7f0e")}}};
        j.cosigs = {c0, c1};
        const auto put = [&](const JointRec &x, const Identity &by, bool asSigner = true) {
            const SignedMsg s = sign(by, Kind::Head, target, recordBody(quint64(T + kH), 8, x.encode()));
            return k.putSigned(Kind::Head, target, s, by.publicKey(), at(1), T, asSigner);
        };
        JointRec one = j;
        one.cosigs = {c0};
        QCOMPARE(put(one, *second), Rejected);                         // required is 2: exactly 2
        JointRec twice = j;
        twice.cosigs = {c0, c0};
        QCOMPARE(put(twice, *second), Rejected);                       // one signer twice
        JointRec range = j;
        range.cosigs = {c0, CoSigRec{2, c1.sigs}};
        QCOMPARE(put(range, *second), Rejected);                       // no key 2
        QCOMPARE(put(j, *Identity::generate()), Rejected);             // the record signer is no key of the grant
        QCOMPARE(rs.verified(), 0);
        JointRec swapped = j;
        swapped.cosigs = {CoSigRec{0, c1.sigs}, CoSigRec{1, c0.sigs}};
        QCOMPARE(put(swapped, *second), Rejected);                     // each cosig under its own key
        QCOMPARE(put(j, *second), Stored);                             // signed by a grant key that is not the owner
        QCOMPARE(put(j, *owner, false), Older);                        // the same head again
        // once a joint head is held, an owner-key-only head (number 0) no longer replaces it, whatever its seq
        QCOMPARE(k.putSigned(Kind::Head, target, sign(*owner, Kind::Head, target, headBody("sid1", 99, QByteArray(32, 0), T + 2 * kH)),
                             owner->publicKey(), at(1), T),
                 Older);
    }

    // multi-author-set.md 1.1 and 1.3: a valid grant, the grant's target and id, a short id, no name; the order by
    // grant number first
    void jointHeadChecks()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const auto owner = Identity::generate();
        const QList<std::shared_ptr<Identity>> keys{Identity::generate(), Identity::generate(), Identity::generate()};
        const QByteArray id = "set-1", target = setHead(owner->publicKey(), id);
        const auto base = [&] {
            Joint j;
            j.g.id = id;
            j.g.number = 1;
            j.g.required = 2;
            j.h.id = id;
            j.h.seq = 5;
            j.h.root = QByteArray(32, '\x40');
            j.by = {0, 2};
            return j;
        };
        const auto put = [&](const Joint &j, int by = 1, const QByteArray &tgt = {}) {
            const QByteArray to = tgt.isEmpty() ? target : tgt;
            return k.putSigned(Kind::Head, to, jointHead(*owner, keys, j, *keys[by], T + kH, to), keys[by]->publicKey(), at(1), T, true);
        };
        Joint j = base();
        j.g.required = 4;                                              // more than the keys
        j.by = {0, 1, 2};
        QCOMPARE(put(j), Rejected);
        j = base();
        j.g.number = 0;
        QCOMPARE(put(j), Rejected);
        j = base();
        j.h.name = "named";                                            // a joint head has no name
        QCOMPARE(put(j), Rejected);
        j = base();
        j.h.id = "set-2";                                              // Head.id is Grant.id
        QCOMPARE(put(j), Rejected);
        j = base();
        j.g.id = j.h.id = QByteArray(17, 'l');                         // at most 16 B
        QCOMPARE(put(j, 1, setHead(owner->publicKey(), j.g.id)), Rejected);
        j = base();
        QCOMPARE(put(j, 1, setHead(keys[1]->publicKey(), id)), Rejected);   // the owner's target, not the signer's
        QCOMPARE(rs.verified(), 0);
        j = base();
        j.grantSig = keys[0]->sign(QByteArray("ed3k v1 set grant") + j.g.encode());   // not by the owner
        QCOMPARE(put(j), Rejected);
        QCOMPARE(rs.verified(), 1);
        j = base();
        QCOMPARE(put(j), Stored);
        QCOMPARE(rs.verified(), 5);                                    // grant, two cosigs, the record
        j.h.seq = 6;
        QCOMPARE(put(j), Stored);
        // a later grant outranks every head of an earlier one, whatever its seq
        Joint later = base();
        later.g.number = 2;
        later.h.seq = 1;
        QCOMPARE(put(later), Stored);
        Joint earlier = base();
        earlier.h.seq = 100;
        QCOMPARE(put(earlier), Older);
        // a duplicate key in the grant
        RecordStore rs2(false);
        const QList<std::shared_ptr<Identity>> dup{keys[0], keys[0]};
        Joint d = base();
        d.by = {0, 1};
        QCOMPARE(rs2.kinds()->putSigned(Kind::Head, target, jointHead(*owner, dup, d, *keys[0], T + kH, target), keys[0]->publicKey(), at(1), T, true),
                 Rejected);
    }

    // hidden-set.md 3 with the vectors: signer required, signed over base, the target of signer's day, the day
    // before or after, data 12 to 256 B, deleted 48 h after its day began, the order seq, lower data, expires
    void hiddenChecks()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const auto key = sampleKey();
        const qint64 day = T / kD;
        const QByteArray target = hx("3566278da07fab366afdbc5f4d76265c");
        QCOMPARE(hiddenTarget(key->publicKey(), day), target);
        SignedMsg v;
        v.body = hx("08808cbbd6063a3c0801123852c0689ff3ae35d6a8fb0a902955e9cae8e7f47c8bd1f233a460ebb988ca1783e5d9e4e1"
                    "f16c52a418dbf47e9acb7988a9e2ac06a8157ff6");
        v.sigs = {{1, hx("41749de6cbfbfa18b605ad7415fbbbc053f00ab1425d76e708304ccefc41c2f0"
                         "e4ccf1b5de2bd1efd0b5efdda27fcb17b5d8c08b135dc2f87bfc1d9a98909104")}};
        QCOMPARE(k.putSigned(Kind::Hidden, target, v, key->publicKey(), at(1), T, false), Rejected);   // no signer
        QCOMPARE(k.putSigned(Kind::Hidden, hiddenTarget(key->publicKey(), day + 2), v, key->publicKey(), at(1), T, true), Rejected);
        QCOMPARE(rs.verified(), 0);
        QCOMPARE(k.putSigned(Kind::Hidden, target, v, key->publicKey(), at(1), T, true), Stored);
        // stored on the next day under the next target, until 48 h after that day began
        QCOMPARE(k.putSigned(Kind::Hidden, hiddenTarget(key->publicKey(), day + 1), v, key->publicKey(), at(1), T, true), Stored);
        const auto sealed = [&](quint64 seq, const QByteArray &data, qint64 expires, qint64 d = 0) {
            SealedRec s;
            s.seq = seq;
            s.data = data;
            const QByteArray body = recordBody(quint64(expires), 7, s.encode());
            const QByteArray to = hiddenTarget(key->publicKey(), day + d);
            return qMakePair(to, sign(*key, Kind::Hidden, hiddenBase(key->publicKey()), body));
        };
        const auto put = [&](const QPair<QByteArray, SignedMsg> &x) { return k.putSigned(Kind::Hidden, x.first, x.second, key->publicKey(), at(2), T, true); };
        QCOMPARE(put(sealed(1, QByteArray(11, 'd'), T + kH, -1)), Rejected);
        QCOMPARE(put(sealed(1, QByteArray(257, 'd'), T + kH, -1)), Rejected);
        QCOMPARE(put(sealed(1, QByteArray(12, 'd'), T + 7 * kD, -1)), Stored);      // the day before
        // signed over the target instead of base
        SealedRec s;
        s.seq = 2;
        s.data = QByteArray(20, 'e');
        const QByteArray body = recordBody(quint64(T + kH), 7, s.encode());
        QCOMPARE(k.putSigned(Kind::Hidden, hiddenTarget(key->publicKey(), day - 1), sign(*key, Kind::Hidden, hiddenTarget(key->publicKey(), day - 1), body),
                             key->publicKey(), at(2), T, true),
                 Rejected);
        // the order: higher seq; same seq lower data; same data later expires
        QCOMPARE(put(sealed(1, QByteArray(12, 'e'), T + kH, -1)), Older);
        QCOMPARE(put(sealed(1, QByteArray(12, 'c'), T + kH, -1)), Stored);
        QCOMPARE(put(sealed(1, QByteArray(12, 'c'), T + kH, -1)), Older);
        QCOMPARE(put(sealed(1, QByteArray(12, 'c'), T + 2 * kH, -1)), Stored);
        QCOMPARE(put(sealed(2, QByteArray(12, 'z'), T + kH, -1)), Stored);
        KadAnswerMsg a;
        k.find(Kind::Hidden, target, 0, &a, T);
        QCOMPARE(a.sets.size(), 1);
        QCOMPARE(a.sets[0].body, v.body);
        // the one of the day before goes 48 h after its day began, though it expires in 7 days
        QCOMPARE(put(sealed(3, QByteArray(12, 'a'), T + 7 * kD, -1)), Stored);
        rs.expire(T + kD - 1);
        QCOMPARE(k.held(Kind::Hidden, hiddenTarget(key->publicKey(), day - 1)), 1);
        rs.expire(T + kD);
        QCOMPARE(k.held(Kind::Hidden, hiddenTarget(key->publicKey(), day - 1)), 0);
    }

    // ip-diversity 2.4: HEAD and HIDDEN records over all targets, 1,024 a host and 4,096 a site, at the address of
    // the Store that last stored them; replacing one from the same host adds none
    void headsOverAllTargets()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        k.headsPerHost = 2;
        k.headsPerSite = 3;
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 5; ++i) ids << Identity::generate();
        const auto put = [&](int who, const Endpoint &from, quint64 seq = 1) {
            const QByteArray to = setHead(ids[who]->publicKey(), "x");
            return k.putSigned(Kind::Head, to, sign(*ids[who], Kind::Head, to, headBody("x", seq, QByteArray(32, 'r'), T + kH)),
                               ids[who]->publicKey(), from, T);
        };
        QCOMPARE(put(0, at(1, 1)), Stored);
        const auto key = ids[1];
        const QByteArray hidden = hiddenTarget(key->publicKey(), T / kD);
        SealedRec s;
        s.data = QByteArray(16, 'h');
        QCOMPARE(k.putSigned(Kind::Hidden, hidden, sign(*key, Kind::Hidden, hiddenBase(key->publicKey()), recordBody(quint64(T + kH), 7, s.encode())),
                             key->publicKey(), at(1, 1), T, true),
                 Stored);                                              // HIDDEN counts with HEAD
        QCOMPARE(put(2, at(1, 1)), Rejected);                          // a third from the host
        QCOMPARE(put(0, at(1, 1), 2), Stored);                         // replacing from the same host adds none
        QCOMPARE(put(2, at(1, 2)), Stored);
        QCOMPARE(put(3, at(1, 3)), Rejected);                          // a fourth from the site
        QCOMPARE(put(0, at(2, 1), 3), Stored);                         // a re-store elsewhere moves the count there
        QCOMPARE(put(3, at(1, 3)), Stored);
    }

    // multi-author-set.md 3.4: a PART: target from its fields (vectors-v1.md), the certificate, sizes, the order,
    // 8 a host and 32 a site per target at the Store's address, 1,024 a target, answers of 16
    void partChecks()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const auto author = sampleKey();
        const QByteArray issuerKey = hx("a5a4a7a6a1a0a3a2adacafaea9a8abaab5b4b7b6b1b0b3b2bdbcbfbeb9b8bbba");
        const QByteArray vectorTarget = hx("804fa4f5ecc00a2337fc07d81ac0510c");
        const auto body = [&](const QByteArray &setKey, quint64 seq, const QByteArray &root, qint64 expires, const std::optional<CertRec> &cert = {}) {
            PartRec p;
            p.setKey = setKey;
            p.id = "sid1";
            p.cert = cert;
            p.seq = seq;
            p.root = root;
            p.size = 10;
            return recordBody(quint64(expires), 9, p.encode());
        };
        const auto put = [&](const Identity &by, const QByteArray &to, const QByteArray &b, const Endpoint &from = at(1), bool signer = false) {
            return k.putSigned(Kind::Part, to, sign(by, Kind::Part, to, b), by.publicKey(), from, T, signer);
        };
        // the vector's target, with a certificate of the sample issuer (whose key signs nothing here): the target
        // holds, the certificate's signature then fails
        CertRec foreign;
        foreign.issuer = issuerKey;
        foreign.sigs = {{1, QByteArray(64, '\x01')}};
        QCOMPARE(put(*author, vectorTarget, body(author->publicKey(), 1, QByteArray(32, 'r'), T + kH, foreign)), Rejected);
        QCOMPARE(rs.verified(), 1);
        QCOMPARE(put(*author, randomBytes(16), body(author->publicKey(), 1, QByteArray(32, 'r'), T + kH, foreign)), Rejected);
        QCOMPARE(rs.verified(), 1);                                    // another target: no check
        // a certificate of an issuer this test holds
        const auto issuer = Identity::generate();
        const auto cert = [&](const Identity &forKey, quint64 expires, const QString &name = "Jo") {
            CertRec c;
            c.issuer = issuer->publicKey();
            c.name = name;
            c.expires = expires;
            c.sigs = {{1, issuer->sign(QByteArray("ed3k v1 part cert") + forKey.publicKey() + be64(expires) + name.toUtf8())}};
            return c;
        };
        const QByteArray setKey = randomBytes(32);
        const QByteArray open = H("ed3k v1 parts", setKey + "sid1", 16), closed = H("ed3k v1 parts", setKey + "sid1" + issuer->publicKey(), 16);
        QCOMPARE(put(*author, closed, body(setKey, 1, QByteArray(32, 'r'), T + kH, cert(*author, 0))), Stored);   // never expires
        QCOMPARE(put(*author, closed, body(setKey, 2, QByteArray(32, 'r'), T + kH, cert(*author, quint64(T)))), Rejected);   // expired
        QCOMPARE(put(*author, closed, body(setKey, 2, QByteArray(32, 'r'), T + 2 * kH, cert(*author, quint64(T + kH)))), Rejected);   // outlives it
        QCOMPARE(put(*author, closed, body(setKey, 2, QByteArray(32, 'r'), T + kH, cert(*author, 0, QString(65, 'n')))), Rejected);
        const auto other = Identity::generate();
        QCOMPARE(put(*other, closed, body(setKey, 1, QByteArray(32, 'r'), T + kH, cert(*author, 0))), Rejected);   // another author's
        QCOMPARE(put(*author, closed, body(setKey, 2, QByteArray(32, 'r'), T + kH)), Rejected);   // no certificate: another target
        QCOMPARE(put(*author, open, body(setKey, 1, QByteArray(31, 'r'), T + kH)), Rejected);
        QCOMPARE(put(*author, open, body(QByteArray(31, 'k'), 1, QByteArray(32, 'r'), T + kH)), Rejected);
        // the order per author: seq, lower root, later expires
        QCOMPARE(put(*author, open, body(setKey, 5, QByteArray(32, 'm'), T + kH)), Stored);
        QCOMPARE(put(*author, open, body(setKey, 4, QByteArray(32, 'a'), T + 2 * kH)), Older);
        QCOMPARE(put(*author, open, body(setKey, 5, QByteArray(32, 'n'), T + 2 * kH)), Older);
        QCOMPARE(put(*author, open, body(setKey, 5, QByteArray(32, 'a'), T + kH)), Stored);
        QCOMPARE(put(*author, open, body(setKey, 5, QByteArray(32, 'a'), T + kH)), Older);
        QCOMPARE(put(*author, open, body(setKey, 5, QByteArray(32, 'a'), T + 2 * kH)), Stored);
        // 8 a host per target, also a follower's store with signer counts at its own address
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 40; ++i) ids << Identity::generate();
        for (int i = 0; i < 7; ++i) QCOMPARE(put(*ids[i], open, body(setKey, 1, QByteArray(32, 'r'), T + kH), at(1)), Stored);
        QCOMPARE(put(*ids[7], open, body(setKey, 1, QByteArray(32, 'r'), T + kH), at(1), true), Rejected);
        QCOMPARE(put(*ids[7], open, body(setKey, 1, QByteArray(32, 'r'), T + kH), at(1, 2), true), Stored);
        for (int i = 8; i < 31; ++i) QCOMPARE(put(*ids[i], open, body(setKey, 1, QByteArray(32, 'r'), T + kH), at(1, 3 + i / 8)), Stored);
        QCOMPARE(put(*ids[31], open, body(setKey, 1, QByteArray(32, 'r'), T + kH), at(1, 9)), Rejected);   // the 33rd of the site
        // the target's room
        k.partsPerTarget = 32;
        QCOMPARE(put(*ids[32], open, body(setKey, 1, QByteArray(32, 'r'), T + kH), at(2)), Full);
        QVERIFY(k.spill(open, int(Kind::Part), T));
        const QByteArray salt = randomBytes(32);
        rs.setPageSaltForTests(salt);
        KadAnswerMsg a;
        k.find(Kind::Part, open, 0, &a, T);
        QCOMPARE(a.sets.size(), 16);
        QVERIFY(a.more);
        QByteArray low;
        for (const QByteArray &key : std::as_const(a.keys)) {
            const QByteArray p = H("ed3k v1 page", salt + key, 16);
            QVERIFY(low.isEmpty() || low < p);
            low = p;
        }
        KadAnswerMsg b;
        k.find(Kind::Part, open, 16, &b, T);
        QCOMPARE(b.sets.size(), 16);
        QVERIFY(!b.more);
    }

    // fix round, 4: the sites remembered for a group (up to 255) count in the store's bytes while kept, and come
    // off when they end: 300 sites rotating through one set keep the counted bytes equal to what is held
    void rememberedSitesCounted()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray target = randomBytes(16), set(32, 'r');
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 4; ++i) ids << Identity::generate();
        int most = 0;
        for (int i = 0; i < 300; ++i) {
            const qint64 now = T + i;
            const auto &who = ids[i % 4];
            k.putSigned(Kind::Member, target, sign(*who, Kind::Member, target, memberBody(set, now + 270)), who->publicKey(), at(16 + i), now);
            if (i % 10 == 9) k.expire(now);
            most = qMax(most, k.sites(Kind::Member, target, set, now));
            QCOMPARE(rs.bytes(), k.heldBytesForTests());
        }
        QCOMPARE(most, 255);                            // the count saturated, older sites ended meanwhile
        QVERIFY(rs.bytes() > 255 * 64);
        k.expire(T + 300 + 271);                        // expired, kept half their lifetime for the quota (10.8)
        QCOMPARE(rs.bytes(), k.heldBytesForTests());
        QVERIFY(k.heldBytesForTests() > 0);
        k.expire(T + 300 + 4 * kD);                     // half of 7 days after the last store
        QCOMPARE(k.heldBytesForTests(), 0);
        QCOMPARE(rs.bytes(), 0);
    }

    // file-set.md 6: MEMBER records: sizes, 3 a set by the rules of 10.8, 4 sets a key and 16 a site, 64 sets
    // a target, site counts (a Store with signer adds none), answers by sites, then page order, 16 an answer
    void memberRules()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray target = randomBytes(16);
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 20; ++i) ids << Identity::generate();
        const auto put = [&](int who, const QByteArray &set, const Endpoint &from, bool signer = false, qint64 expires = T + kH,
                             qint64 now = T) {
            return k.putSigned(Kind::Member, target, sign(*ids[who], Kind::Member, target, memberBody(set, expires)), ids[who]->publicKey(), from, now, signer);
        };
        const QByteArray s1(32, '1'), s2(32, '2'), s3(32, '3');
        const QByteArray salt = randomBytes(32);
        rs.setPageSaltForTests(salt);
        QCOMPARE(put(0, QByteArray(31, 's'), at(1)), Rejected);
        QCOMPARE(k.putSigned(Kind::Member, target, sign(*ids[0], Kind::Member, target, memberBody(s1, T + kH, QString(256, 'n'))),
                             ids[0]->publicKey(), at(1), T),
                 Rejected);
        // 10.8 (spec 334c62b): the 3 kept by H("ed3k v1 keep", salt || target || set || site), lowest kept; S sorted
        // by that rank
        QList<Endpoint> S;
        for (int i = 0; i < 30; ++i) S << at(100 + i);
        const auto rank = [&](const Endpoint &e) { return H("ed3k v1 keep", salt + target + s1 + groupKey(e, Group::Site), 32); };
        std::sort(S.begin(), S.end(), [&](const Endpoint &x, const Endpoint &y) { return rank(x) < rank(y); });
        const auto kept = [&](std::initializer_list<int> who) {
            QSet<QByteArray> want;
            for (int w : who) want.insert(ids[w]->publicKey());
            return k.heldKeysForTests(Kind::Member, target) == want;
        };
        QCOMPARE(put(0, s1, S[1], false, T + 20 * kH), Stored);
        QCOMPARE(put(0, s1, S[1], false, T + 20 * kH), Older);
        QCOMPARE(put(1, s1, S[3], false, T + 20 * kH, T + 1), Stored);
        QCOMPARE(put(2, s1, S[5], false, T + 20 * kH, T + 2), Stored);
        QVERIFY(kept({0, 1, 2}));
        // a site ranked above all kept: not kept, its site counted, STORED; with signer not counted
        QCOMPARE(put(3, s1, S[7], false, T + 20 * kH, T + 3), Stored);
        QVERIFY(kept({0, 1, 2}));
        QCOMPARE(k.sites(Kind::Member, target, s1, T + 3), 4);
        QCOMPARE(put(4, s1, S[8], true, T + 20 * kH, T + 4), Stored);
        QCOMPARE(k.sites(Kind::Member, target, s1, T + 4), 4);
        // a site ranked below the worst kept (S[5], 2's): with signer REJECTED; with a short time left (below half
        // the lifetime, 12 h) not kept; else it takes 2's place
        QCOMPARE(put(5, s1, S[0], true, T + 20 * kH, T + 5), Rejected);
        QCOMPARE(put(5, s1, S[0], false, T + kH, T + 5), Stored);
        QVERIFY(kept({0, 1, 2}));
        QCOMPARE(put(5, s1, S[0], false, T + 20 * kH, T + 6), Stored);
        QVERIFY(kept({0, 1, 5}));
        // rule 2: a site holding a place gives it, not for a short time left
        QCOMPARE(put(6, s1, S[1], false, T + 2 * kH, T + 7), Stored);
        QVERIFY(kept({0, 1, 5}));
        QCOMPARE(put(6, s1, S[1], false, T + 20 * kH, T + 8), Stored);
        QVERIFY(kept({6, 1, 5}));
        // rule 1: a kept publisher from any site; its site counted
        QCOMPARE(put(1, s1, S[9], false, T + 21 * kH, T + 9), Stored);
        QVERIFY(kept({6, 1, 5}));
        QCOMPARE(k.held(Kind::Member, target), 3);
        QCOMPARE(k.sites(Kind::Member, target, s1, T + 9), 6);         // displaced ones count until they would end
        // 10.7 (spec 334c62b): a record stored with signer, then in a direct Store: STORED, its site counted
        QCOMPARE(put(7, s3, at(30), true, T + 20 * kH, T + 10), Stored);
        QCOMPARE(k.sites(Kind::Member, target, s3, T + 10), 0);
        QCOMPARE(put(7, s3, at(30), false, T + 20 * kH, T + 10), Stored);
        QCOMPARE(k.sites(Kind::Member, target, s3, T + 10), 1);
        QCOMPARE(put(7, s3, at(30), false, T + 20 * kH, T + 10), Older);
        // 4 sets a publisher key
        for (int i = 0; i < 3; ++i) QCOMPARE(put(12, QByteArray(32, char('a' + i)), at(20 + i)), Stored);
        QCOMPARE(put(12, s2, at(23)), Stored);
        QCOMPARE(put(12, QByteArray(32, 'z'), at(24)), Rejected);
        // 16 sets a site
        for (int i = 0; i < 16; ++i) QCOMPARE(put(13 + i / 4, QByteArray(31, char('A' + i)) + 'x', at(50, i)), Stored);
        QCOMPARE(put(17, QByteArray(32, 'Y'), at(50, 20)), Rejected);
        // 64 sets a target: FULL, a held set still taken
        k.groupsPerTarget = 22;                                        // s1, s2, s3, 3 of key 12, 16 of site 50: full
        QCOMPARE(put(18, QByteArray(32, 'N'), at(60)), Full);
        QCOMPARE(put(18, s2, at(60)), Stored);
        QVERIFY(k.spill(target, int(Kind::Member), T));
        // answers: s1 (6 sites) first, s2 (2) next, then one site each by H(page, salt || set)
        KadAnswerMsg a;
        k.find(Kind::Member, target, 0, &a, T);
        QCOMPARE(a.sets.size(), 16);
        QVERIFY(a.more);
        QCOMPARE(a.sites.size(), 16);
        QCOMPARE(a.sites[0], 6u);
        QCOMPARE(a.sites[1], 2u);
        RecordMsg rec;
        SetRefRec ref;
        Q_UNUSED(rec)
        const auto setOf = [&](const SignedMsg &s) {
            PbReader r(s.body);
            while (r.next())
                if (r.field() == 5) ref.parse(r.view());
            return ref.set;
        };
        QCOMPARE(setOf(a.sets[0]), s1);
        QCOMPARE(setOf(a.sets[1]), s2);
        // of s1's records the one with the lowest H(page, salt || set || key)
        QByteArray best;
        for (int who : {6, 1, 5}) {
            const QByteArray p = H("ed3k v1 page", salt + s1 + ids[who]->publicKey(), 16);
            if (best.isEmpty() || p < best.left(16)) best = p + ids[who]->publicKey();
        }
        QCOMPARE(a.keys[int(a.sets[0].key)], best.mid(16));
        QByteArray prev;
        for (int i = 2; i < 16; ++i) {
            QCOMPARE(a.sites[i], 1u);
            const QByteArray p = H("ed3k v1 page", salt + setOf(a.sets[i]), 16);
            QVERIFY(prev.isEmpty() || prev < p);
            prev = p;
        }
        KadAnswerMsg b;
        k.find(Kind::Member, target, 16, &b, T);
        QCOMPARE(b.sets.size(), 22 - 16);
    }

    // 10.8 (spec 334c62b): a set counts for its key at least half the kind's lifetime from its store, also when its
    // record expired earlier: short-lived records cannot use the 4 sets of a key again and again
    // review of 0862668, H-1: MEMBER, ALIAS and CLAIM records kept for the quota only (these kinds have no bound of
    // their own over all targets: overall() is -1) still count for their host: a host at maxPerHost whose records
    // expired stores no further record until they go, half the kind's lifetime after their store
    void kindQuotaCountsForTheHost_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("MEMBER") << int(Kind::Member);
        QTest::newRow("ALIAS") << int(Kind::Alias);
        QTest::newRow("CLAIM") << int(Kind::Claim);
    }
    void kindQuotaCountsForTheHost()
    {
        QFETCH(int, kind);
        RecordStore rs(false);
        rs.maxPerHost = 8;
        KindStore &k = *rs.kinds();
        int named = 0;
        // one key a record (the kinds' own per-key limits play no part), one host
        const auto put = [&](qint64 now) {
            const auto who = Identity::generate();
            const int i = named++;
            QByteArray target, body;
            if (kind == int(Kind::Member)) {
                target = H("member host test", QByteArray::number(i), 16);
                body = memberBody(QByteArray(32, char('a' + i % 26)), now + 600);
            } else if (kind == int(Kind::Alias)) {
                const QByteArray id = QByteArray::number(i).rightJustified(24, '0');
                target = aliasTarget("ed2k", id);
                body = aliasBody("ed2k", id, QByteArray(32, 'r'), now + 600);
            } else {
                const QByteArray name = "name" + QByteArray(1, char('a' + i % 26)) + QByteArray(1, char('a' + i / 26 % 26));
                target = claimTarget(name);
                body = claimBody(name, QByteArray(32, 'z'), now + 600);
            }
            return k.putSigned(Kind(kind), target, sign(*who, Kind(kind), target, body), who->publicKey(), at(1), now);
        };
        for (int i = 0; i < 8; ++i) QCOMPARE(put(T), Stored);
        QCOMPARE(put(T), Rejected);
        // the reviewer's experiment C for these kinds: records with a short `expires`, a batch after each expiry.
        // Kept for 10.8 only, they still count for the host, so no later batch gets past its limit
        for (int c = 1; c <= 5; ++c) {
            rs.expire(T + c * 700 - 99);
            QCOMPARE(rs.records(), 8);
            QCOMPARE(rs.quotaHeld(), 8);
            int more = 0;
            for (int i = 0; i < 8; ++i) more += put(T + c * 700) == Stored;
            QCOMPARE(more, 0);
        }
        rs.expire(T + 7 * kD / 2);                      // half the lifetime from their store: gone
        QCOMPARE(rs.records(), 0);
        QCOMPARE(rs.quotaHeld(), 0);
        QCOMPARE(put(T + 7 * kD / 2), Stored);
    }

    void memberQuotaHeld()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray target = randomBytes(16);
        const auto who = Identity::generate();
        const auto put = [&](char set, qint64 now, qint64 life) {
            return k.putSigned(Kind::Member, target, sign(*who, Kind::Member, target, memberBody(QByteArray(32, set), now + life)),
                               who->publicKey(), at(1), now);
        };
        for (int i = 0; i < 4; ++i) QCOMPARE(put(char('a' + i), T, 600), Stored);
        QCOMPARE(rs.records(), 4);
        const qint64 before = rs.bytes();
        rs.expire(T + 601);
        // third audit, N2: kept for the quota only, they keep no body (here 384 B less each: 224 B of body and
        // signature, 160 B of other bookkeeping); review of 0862668, H-1: they still count as records of the
        // node, at their reduced size
        QCOMPARE(rs.records(), 4);
        QCOMPARE(rs.quotaHeld(), 4);
        QVERIFY2(rs.bytes() <= before - 4 * 300, qPrintable(QString("%1 %2").arg(rs.bytes()).arg(before)));
        QCOMPARE(rs.bytes(), k.heldBytesForTests());
        KadAnswerMsg a;
        k.find(Kind::Member, target, 0, &a, T + 601);
        QCOMPARE(a.sets.size(), 0);                                    // expired: no longer answered
        QCOMPARE(put('e', T + 601, kH), Rejected);
        // half the kind's lifetime (7 days, the list of 16), not of the 24 h signed until 2026-12-20 (fourth fix
        // round, 4)
        const qint64 half = 7 * kD / 2;
        rs.expire(T + half - 1);
        QCOMPARE(put('e', T + half - 1, kH), Rejected);
        rs.expire(T + half);
        QCOMPARE(put('e', T + half, kH), Stored);
        // so is the guard against short expires: against kept records of 2 days left, one of 1 day is not kept
        RecordStore g(false);
        const QByteArray salt = randomBytes(32), set(32, 'g');
        g.setPageSaltForTests(salt);
        QList<Endpoint> S;
        for (int i = 0; i < 20; ++i) S << at(100 + i);
        const auto rank = [&](const Endpoint &e) { return H("ed3k v1 keep", salt + target + set + groupKey(e, Group::Site), 32); };
        std::sort(S.begin(), S.end(), [&](const Endpoint &x, const Endpoint &y) { return rank(x) < rank(y); });
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 4; ++i) ids << Identity::generate();
        const auto guard = [&](int who, const Endpoint &from, qint64 life) {
            return g.kinds()->putSigned(Kind::Member, target, sign(*ids[who], Kind::Member, target, memberBody(set, T + life)),
                                        ids[who]->publicKey(), from, T);
        };
        QCOMPARE(guard(0, S[1], 2 * kD), Stored);
        QCOMPARE(guard(1, S[3], 2 * kD), Stored);
        QCOMPARE(guard(2, S[5], 2 * kD), Stored);
        QCOMPARE(guard(3, S[0], kD), Stored);                          // not kept: 1 day < min(2 days, 3.5 days)
        // fourth fix round, 5: a set kept for the quota only does not count toward the sets of a target
        RecordStore f(false);
        f.kinds()->groupsPerTarget = 1;
        const auto set1 = [&](int who, char c, qint64 life, qint64 now, const Endpoint &from) {
            return f.kinds()->putSigned(Kind::Member, target, sign(*ids[who], Kind::Member, target, memberBody(QByteArray(32, c), now + life)),
                                        ids[who]->publicKey(), from, now);
        };
        QCOMPARE(set1(0, 'x', 600, T, at(1)), Stored);
        QCOMPARE(set1(1, 'y', kH, T, at(2)), Full);
        f.expire(T + 601);
        QCOMPARE(set1(1, 'y', kH, T + 601, at(2)), Stored);
        QCOMPARE(g.kinds()->heldKeysForTests(Kind::Member, target),
                 QSet<QByteArray>({ids[0]->publicKey(), ids[1]->publicKey(), ids[2]->publicKey()}));
    }

    // alias.md 1 and 3: sizes and grammar, the target from scheme and id (vectors-v1.md), checked an hour ahead at
    // most (usenet-post.md 6.1), 2 roots a key and 8 a site, 64 roots a target; unknown schemes stored
    void aliasRules()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray id = hx("5a5b58595e5f5c5d52535051565754550000000000000010");
        QCOMPARE(aliasTarget("ed2k", id).toHex(), QByteArray("9f8d46b06d714c56e4648bf6aa932c32"));
        const auto key = Identity::generate();
        const auto put = [&](const QByteArray &to, const QByteArray &body, const Endpoint &from = at(1), const Identity *by = nullptr) {
            const Identity &w = by ? *by : *key;
            return k.putSigned(Kind::Alias, to, sign(w, Kind::Alias, to, body), w.publicKey(), from, T);
        };
        const QByteArray target = aliasTarget("ed2k", id), root(32, 'r');
        QCOMPARE(put(target, aliasBody("ED2K", id, root, T + kH)), Rejected);   // lower case
        QCOMPARE(put(aliasTarget(QByteArray(17, 'a'), id), aliasBody(QByteArray(17, 'a'), id, root, T + kH)), Rejected);
        QCOMPARE(put(aliasTarget("ed2k", ""), aliasBody("ed2k", "", root, T + kH)), Rejected);
        QCOMPARE(put(aliasTarget("ed2k", QByteArray(65, 'i')), aliasBody("ed2k", QByteArray(65, 'i'), root, T + kH)), Rejected);
        QCOMPARE(put(target, aliasBody("ed2k", id, QByteArray(31, 'r'), T + kH)), Rejected);
        QCOMPARE(put(randomBytes(16), aliasBody("ed2k", id, root, T + kH)), Rejected);
        const auto with = [&](const std::function<void(AliasRec &)> &f) {
            AliasRec a;
            a.scheme = "ed2k";
            a.id = id;
            a.root = root;
            f(a);
            return recordBody(quint64(T + kH), 11, a.encode());
        };
        QCOMPARE(put(target, with([](AliasRec &a) { a.name = QString(256, 'n'); })), Rejected);
        QCOMPARE(put(target, with([](AliasRec &a) { a.entry = QString(256, 'e'); })), Rejected);
        QCOMPARE(put(target, with([](AliasRec &a) { a.password = QString(129, 'p'); })), Rejected);
        QCOMPARE(put(target, with([](AliasRec &a) { a.checked = quint64(T + kH + 1); })), Rejected);
        QCOMPARE(rs.verified(), 0);
        QCOMPARE(put(target, with([](AliasRec &a) { a.checked = quint64(T + kH); a.entry = QString(255, 'e'); a.password = QString(128, 'p'); })), Stored);
        QCOMPARE(put(aliasTarget("x-other", "abc"), aliasBody("x-other", "abc", root, T + kH)), Stored);   // a scheme not known
        // 2 roots a key, 8 a site; 64 roots a target
        QCOMPARE(put(target, aliasBody("ed2k", id, QByteArray(32, 's'), T + kH)), Stored);
        QCOMPARE(put(target, aliasBody("ed2k", id, QByteArray(32, 't'), T + kH)), Rejected);
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 8; ++i) ids << Identity::generate();
        for (int i = 0; i < 6; ++i) QCOMPARE(put(target, aliasBody("ed2k", id, QByteArray(32, char('a' + i)), T + kH), at(1, 2 + i), ids[i].get()), Stored);
        QCOMPARE(put(target, aliasBody("ed2k", id, QByteArray(32, 'x'), T + kH), at(1, 9), ids[6].get()), Rejected);   // a ninth root of the site
        QCOMPARE(put(target, aliasBody("ed2k", id, QByteArray(32, 'a'), T + kH), at(1, 9), ids[6].get()), Stored);   // a root it holds
        k.groupsPerTarget = 8;
        QCOMPARE(put(target, aliasBody("ed2k", id, QByteArray(32, 'y'), T + kH), at(2), ids[7].get()), Full);
        KadAnswerMsg a;
        k.find(Kind::Alias, target, 0, &a, T);
        QCOMPARE(a.aliases.size(), 8);
        QCOMPARE(a.sites.size(), 8);
        QCOMPARE(a.sites, QList<quint64>(8, 1));                       // root 'a' from two hosts of one site: 1
    }

    // alias.md 3 (spec 334c62b): records, sites and limits per claim tuple (root, rel, entry, password): a forged
    // password is a tuple of its own and inherits no sites; 2 tuples a key, 64 a target; one record per tuple shown
    void aliasTuples()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray salt = randomBytes(32);
        rs.setPageSaltForTests(salt);
        const QByteArray id = "tuple-id", target = aliasTarget("ed2k", id), root(32, 'r');
        const auto body = [&](const QString &password, const QString &entry = {}, quint64 rel = 0) {
            AliasRec a;
            a.scheme = "ed2k";
            a.id = id;
            a.root = root;
            a.rel = rel;
            a.entry = entry;
            a.password = password;
            return recordBody(quint64(T + kH), 11, a.encode());
        };
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 8; ++i) ids << Identity::generate();
        const auto put = [&](int who, const QByteArray &b, const Endpoint &from) {
            return k.putSigned(Kind::Alias, target, sign(*ids[who], Kind::Alias, target, b), ids[who]->publicKey(), from, T);
        };
        // three honest sites for the plain tuple, one for a forged password: two tuples, sites 3 and 1
        for (int i = 0; i < 3; ++i) QCOMPARE(put(i, body({}), at(1 + i)), Stored);
        QCOMPARE(put(3, body("forged"), at(9)), Stored);
        QCOMPARE(k.held(Kind::Alias, target), 4);                       // 3 a tuple: per root it would be 3
        KadAnswerMsg a;
        k.find(Kind::Alias, target, 0, &a, T);
        QCOMPARE(a.aliases.size(), 2);
        QCOMPARE(a.sites, QList<quint64>({3, 1}));
        // 2 tuples a key: an entry and a rel are tuples too; the key's site ranks above the three kept for the plain
        // tuple, so that its plain tuple would not be kept: the limits hold for it all the same (10.8)
        const QByteArray plain = root + be64(0) + be64(0);
        const auto rank = [&](const Endpoint &e) { return H("ed3k v1 keep", salt + target + plain + groupKey(e, Group::Site), 32); };
        const QByteArray kept = qMax(qMax(rank(at(1)), rank(at(2))), rank(at(3)));
        int other = 20;
        while (rank(at(other)) < kept) ++other;
        QCOMPARE(put(4, body({}, "a.bin"), at(other)), Stored);
        QCOMPARE(put(4, body({}, {}, 7), at(other)), Stored);
        QCOMPARE(put(4, body("x"), at(other)), Rejected);
        QCOMPARE(put(4, body({}), at(other)), Rejected);                // the plain tuple is a third one for it
        // of tuples with as many sites, the lower H(page, salt || root || rel || entry || password) first
        KadAnswerMsg o;
        k.find(Kind::Alias, target, 0, &o, T);
        QCOMPARE(o.aliases.size(), 4);
        QByteArray prev;
        for (int i = 1; i < 4; ++i) {
            AliasRec r;
            PbReader rd(o.aliases[i].body);
            while (rd.next())
                if (rd.field() == 11) r.parse(rd.view());
            const QByteArray p = H("ed3k v1 page", salt + r.root + be64(r.rel) + r.entry.toUtf8() + r.password.toUtf8(), 16);
            QVERIFY(prev.isEmpty() || prev < p);
            prev = p;
        }
        // 64 tuples a target: FULL for a new one, a held tuple still taken
        k.groupsPerTarget = 4;
        QCOMPARE(put(5, body("y"), at(30)), Full);
        QCOMPARE(put(5, body("forged"), at(30)), Stored);
    }

    // name.md 2 and 3.2 with the vectors: a NAME under a delegation; the delegation's rules, the signer, grammar and
    // sizes, the target, the order of 3.2, the limit over all targets
    void nameChecks()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const auto root = sampleKey(), signing = secondKey();
        const QByteArray zone = root->publicKey();
        SignedMsg v;
        QVERIFY(v.parse(hx("0af9010880dedad60662f0010a20d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a1204"
                           "626c6f671801224c6564336b3a7365743f6b65793d32356e6a71616d637765666c70766b6c37336a34737a6168686968"
                           "6f63347874336b7463676a6e7061696e67723579686b656e612669643d6d6a7767367a7932760a203d4017c3e843895a"
                           "92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c1080e9b5d606188083d4d70620012a4408011240c3db1fdb"
                           "cd2ce72c6bf3a9f59ac0b5678b555a2c4114570a4e631b6c0299b6b026151c568af38a1166c852375f4ebb6a161cdea7"
                           "174a80b8e6b37748cf5bcd0b1a44080112408dd07a5ee5c272a93f5f8050cb3a47aff5394c646d24725e5b97f973d534"
                           "049268a610126e881012955054671bcabcce2c6badfbe062f435537194a8e587e107")));
        const QByteArray blog = hx("80e8e94c80bf0dcdfdc391068e11d91c");
        QCOMPARE(nameTarget(zone, "blog"), blog);
        QCOMPARE(k.putSigned(Kind::Name, blog, v, zone, at(1), T, true), Rejected);   // the root key did not sign it
        QCOMPARE(k.putSigned(Kind::Name, blog, v, signing->publicKey(), at(1), T, true), Stored);
        QCOMPARE(rs.verified(), 2);                                    // delegation and record
        const quint64 issued = quint64(T), ends = quint64(T + 30 * kD);
        const auto put = [&](const QByteArray &label, const QByteArray &body, const Identity &by, const QByteArray &to = {}) {
            const QByteArray tgt = to.isEmpty() ? nameTarget(zone, label) : to;
            return k.putSigned(Kind::Name, tgt, sign(by, Kind::Name, tgt, body), by.publicKey(), at(2), T, true);
        };
        const DelegationRec d = delegation(*root, signing->publicKey(), issued, ends);
        const auto del = [&](const QByteArray &label, const DelegationRec &x, qint64 expires = T + kH) {
            return put(label, nameBody(zone, QString::fromUtf8(label), 1, expires, {"ed3k:set?id=x"}, x), *signing);
        };
        QCOMPARE(del("a", delegation(*root, zone, issued, ends)), Rejected);          // its key is the root
        QCOMPARE(del("a", delegation(*root, signing->publicKey(), quint64(T + kH + 1), ends)), Rejected);   // issued ahead
        QCOMPARE(del("a", delegation(*root, signing->publicKey(), issued, issued + 90 * kD + 1)), Rejected);   // over 90 days
        QCOMPARE(del("a", delegation(*root, signing->publicKey(), issued - 10 * kD, quint64(T))), Rejected);   // passed
        QCOMPARE(del("a", delegation(*root, signing->publicKey(), issued, issued)), Rejected);   // not after issued
        QCOMPARE(del("a", delegation(*root, signing->publicKey(), issued, ends, 2)), Rejected);   // no bit 0
        QCOMPARE(del("a", delegation(*root, signing->publicKey(), issued, quint64(T + kH))), Stored);
        QCOMPARE(del("b", delegation(*root, signing->publicKey(), issued, quint64(T + kH)), T + kH + 1), Rejected);   // outlives it
        QCOMPARE(put("c", nameBody(zone, "c", 1, T + kH, {"ed3k:x"}, d), *root), Rejected);   // a delegation, signed by another key
        QCOMPARE(put("c", nameBody(zone, "c", 1, T + kH), *signing), Rejected);   // no delegation, not the zone
        const int checks = rs.verified();
        DelegationRec forged = d;
        forged.sigs = {{1, signing->sign("not the delegation")}};
        QCOMPARE(del("d", forged), Rejected);
        QCOMPARE(rs.verified(), checks + 1);
        // grammar and sizes
        for (const QByteArray &label : {QByteArray("Blog"), QByteArray("xn--abc"), QByteArray("-a"), QByteArray("a-"), QByteArray("a..b"),
                                        QByteArray("a.b.c.d.e.f.g.h.i"), QByteArray(64, 'a'), QByteArray(63, 'a') + '.' + QByteArray(63, 'b') + '.'
                                                                                                   + QByteArray(63, 'c') + '.' + QByteArray(62, 'd')})
            QCOMPARE(put(label, nameBody(zone, QString::fromUtf8(label), 1, T + kH), *root), Rejected);
        QCOMPARE(put("e", nameBody(zone, "e", 1, T + kH, {"ed3k:a", "ed3k:b", "ed3k:c", "ed3k:d", "ed3k:e"}), *root), Rejected);
        QCOMPARE(put("e", nameBody(zone, "e", 1, T + kH, {"http:/"}), *root), Rejected);
        QCOMPARE(put("e", nameBody(zone, "e", 1, T + kH, {"ed3k:"}), *root), Rejected);   // at least 6 B
        QCOMPARE(put("e", nameBody(zone, "e", 1, T + kH, {"ed3k:" + QString(300, 'x'), "ed3k:" + QString(300, 'y')}), *root), Rejected);
        QCOMPARE(put("e", nameBody(zone, "e", 1, T + kH, {}, {}, QByteArray(31, 's')), *root), Rejected);
        QCOMPARE(put("e", nameBody(zone, "e", 1, T + kH, {}, {}, QByteArray(32, 's')), *root), Stored);   // neither links: not in use
        QCOMPARE(put("e", nameBody(zone, "e", 1, T + kH), *root, randomBytes(16)), Rejected);
        QCOMPARE(put("", nameBody(zone, "", 1, T + kH), *root), Stored);   // the apex
        QCOMPARE(put(QByteArray(63, 'a') + '.' + QByteArray(63, 'b') + '.' + QByteArray(63, 'c') + '.' + QByteArray(61, 'd'),
                     nameBody(zone, QString(63, 'a') + '.' + QString(63, 'b') + '.' + QString(63, 'c') + '.' + QString(61, 'd'), 1, T + kH, {}),
                     *root),
                 Stored);                                              // 253 B
        // the order: rank first, then seq; the same content with a later expires; else the lower body
        QCOMPARE(put("f", nameBody(zone, "f", 5, T + kH), *root), Stored);
        QCOMPARE(put("f", nameBody(zone, "f", 4, T + 2 * kH), *root), Older);
        QCOMPARE(put("f", nameBody(zone, "f", 5, T + 2 * kH), *root), Stored);   // renewal
        QCOMPARE(put("f", nameBody(zone, "f", 5, T + 2 * kH), *root), Older);
        QCOMPARE(put("f", nameBody(zone, "f", 5, T + 2 * kH, {"ed3k:set?id=z"}), *root), Older);   // other content: the lower body
        QCOMPARE(put("f", nameBody(zone, "f", 5, T + 2 * kH, {"ed3k:set?id=a"}), *root), Stored);
        QCOMPARE(put("f", nameBody(zone, "f", 1, T + kH, {"ed3k:x"}, d), *signing), Stored);   // a delegation outranks the root key
        QCOMPARE(put("f", nameBody(zone, "f", 9, T + 3 * kH), *root), Older);
        // spec 334c62b, name.md 3.2: of one rank and seq the lower canonical Name, before a later expires or the
        // lower body: a higher Name loses even with a lower body
        const QByteArray low = nameBody(zone, "m", 5, T + kH, {"ed3k:set?id=a"});
        QByteArray high;
        for (qint64 e = T + kH; e < T + kH + 300 && high.isEmpty(); ++e)
            if (nameBody(zone, "m", 5, e, {"ed3k:set?id=b"}) < low) high = nameBody(zone, "m", 5, e, {"ed3k:set?id=b"});
        QVERIFY(!high.isEmpty());
        QCOMPARE(put("m", low, *root), Stored);
        QCOMPARE(put("m", high, *root), Older);
        // over all targets per host
        k.namesPerHost = k.held(Kind::Name, blog);                     // anything more from the test's host goes
        RecordStore small(false);
        small.kinds()->namesPerHost = 1;
        const QByteArray t1 = nameTarget(zone, "g"), t2 = nameTarget(zone, "h");
        QCOMPARE(small.kinds()->putSigned(Kind::Name, t1, sign(*root, Kind::Name, t1, nameBody(zone, "g", 1, T + kH)), zone, at(3), T), Stored);
        QCOMPARE(small.kinds()->putSigned(Kind::Name, t2, sign(*root, Kind::Name, t2, nameBody(zone, "h", 1, T + kH)), zone, at(3), T), Rejected);
        QCOMPARE(small.kinds()->putSigned(Kind::Name, t1, sign(*root, Kind::Name, t1, nameBody(zone, "g", 2, T + kH)), zone, at(3), T), Stored);
        KadAnswerMsg a;
        k.find(Kind::Name, blog, 0, &a, T);
        QCOMPARE(a.names.size(), 1);
        QCOMPARE(a.names[0].body, v.body);
    }

    // name.md 4.2 with the vectors: a CLAIM; a global label, the target; 2 zones a key, 8 a site; the full target:
    // a zone of at most 1 site gives way (not to a Store with signer); a refused zone lifted above the weakest gets in
    void claimRules()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        SignedMsg v;
        QVERIFY(v.parse(hx("0a3108808cbbd6066a290a05616c6963651220d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f7"
                           "07511a1a4408011240da7930db483cca619828202501b1865634fbda7b2612ff19e3d4d56b8d9631239c3b3c4693f19b"
                           "99e4638a185ae0ac6e3251078c448877ad63cd4e41035ee30a")));
        const QByteArray alice = hx("baad53bb0da6b905a555699f20d3e90d");
        QCOMPARE(claimTarget("alice"), alice);
        QCOMPARE(k.putSigned(Kind::Claim, alice, v, secondKey()->publicKey(), at(1), T), Stored);
        const QByteArray zone = sampleKey()->publicKey();
        QCOMPARE(k.sites(Kind::Claim, alice, zone, T), 1);
        const auto put = [&](const Identity &by, const QByteArray &name, const QByteArray &z, const Endpoint &from, bool signer = false) {
            const QByteArray to = claimTarget(name);
            return k.putSigned(Kind::Claim, to, sign(by, Kind::Claim, to, claimBody(name, z, T + kH)), by.publicKey(), from, T, signer);
        };
        const auto key = Identity::generate();
        QCOMPARE(put(*key, "ab", zone, at(2)), Rejected);              // 3 to 63 B
        QCOMPARE(put(*key, "a.bc", zone, at(2)), Rejected);            // one label
        QCOMPARE(put(*key, "Alice", zone, at(2)), Rejected);
        QCOMPARE(put(*key, "alice", QByteArray(31, 'z'), at(2)), Rejected);
        QCOMPARE(put(*key, "alice", QByteArray(32, 'a'), at(2)), Stored);
        QCOMPARE(put(*key, "alice", QByteArray(32, 'b'), at(2)), Stored);
        QCOMPARE(put(*key, "alice", QByteArray(32, 'c'), at(2)), Rejected);   // a third zone of the key
        // a full target of 4 zones: zone 'b' (1 site), zone 'a' with 2 sites, the vector's zone 1 site, 'd' 3 sites
        k.groupsPerTarget = 4;
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 12; ++i) ids << Identity::generate();
        QCOMPARE(put(*ids[0], "alice", QByteArray(32, 'a'), at(3)), Stored);
        for (int i = 1; i <= 3; ++i) QCOMPARE(put(*ids[i], "alice", QByteArray(32, 'd'), at(3 + i)), Stored);
        QCOMPARE(k.held(Kind::Claim, alice), 7);
        // the weakest of the 1-site zones (vector's and 'b', first stored at once): the lower zone, 'b'; a Store
        // with signer would replace it: REJECTED
        QCOMPARE(put(*ids[4], "alice", QByteArray(32, 'e'), at(20), true), Rejected);
        QCOMPARE(put(*ids[4], "alice", QByteArray(32, 'e'), at(20)), Stored);
        QCOMPARE(k.sites(Kind::Claim, alice, QByteArray(32, 'b'), T), 0);   // gone with its zone
        QCOMPARE(k.sites(Kind::Claim, alice, zone, T), 1);
        QCOMPARE(k.held(Kind::Claim, alice), 7);                       // 'b' had one record, 'e' has one
        // the first stored earlier: the vector's zone stays, 'e' (lower than it) gives way
        QCOMPARE(k.putSigned(Kind::Claim, alice, sign(*ids[5], Kind::Claim, alice, claimBody("alice", QByteArray(32, 'f'), T + 2 * kH)),
                             ids[5]->publicKey(), at(21), T + 60),
                 Stored);
        QCOMPARE(k.sites(Kind::Claim, alice, QByteArray(32, 'e'), T), 0);
        QCOMPARE(k.sites(Kind::Claim, alice, zone, T), 1);
        // now the vector's zone (first stored at T) goes before 'f' (at T + 60), though 'f' is the lower zone
        QCOMPARE(put(*ids[6], "alice", QByteArray(32, 'g'), at(22)), Stored);
        QCOMPARE(k.sites(Kind::Claim, alice, zone, T), 0);
        QCOMPARE(k.sites(Kind::Claim, alice, QByteArray(32, 'f'), T), 1);
        RecordStore full(false);
        KindStore &f = *full.kinds();
        f.groupsPerTarget = 2;
        const auto in = [&](const Identity &by, const QByteArray &z, const Endpoint &from, bool signer = false) {
            const QByteArray to = claimTarget("bob");
            return f.putSigned(Kind::Claim, to, sign(by, Kind::Claim, to, claimBody("bob", z, T + kH)), by.publicKey(), from, T, signer);
        };
        const QByteArray bob = claimTarget("bob");
        for (int i = 0; i < 2; ++i) QCOMPARE(in(*ids[i], QByteArray(32, 'p'), at(30 + i)), Stored);
        for (int i = 2; i < 5; ++i) QCOMPARE(in(*ids[i], QByteArray(32, 'q'), at(30 + i)), Stored);
        QCOMPARE(in(*ids[5], QByteArray(32, 'r'), at(40)), Full);      // the weakest has 2 sites
        QVERIFY(f.spill(bob, int(Kind::Claim), T));
        QCOMPARE(in(*ids[6], QByteArray(32, 'r'), at(41), true), Full);   // signer: no site added, no zone lifted
        QCOMPARE(in(*ids[7], QByteArray(32, 'r'), at(42)), Full);      // 'r' refused from 2 sites: not above 2
        QCOMPARE(in(*ids[10], QByteArray(32, 'r'), at(45)), Stored);   // 3 > 2: in
        QCOMPARE(f.sites(Kind::Claim, bob, QByteArray(32, 'r'), T), 3);   // it keeps its count
        QCOMPARE(f.held(Kind::Claim, bob), 4);                         // 'p' went, its two records with it
        QCOMPARE(in(*ids[8], QByteArray(32, 'p'), at(43)), Full);      // 'p' remembered with 2 sites, 3 not above 3
        QCOMPARE(in(*ids[9], QByteArray(32, 'p'), at(44)), Stored);    // 4 > 3: back
        KadAnswerMsg a;
        f.find(Kind::Claim, bob, 0, &a, T);
        QCOMPARE(a.names.size(), 2);
        QCOMPARE(a.sites, QList<quint64>({4, 3}));
        // a refused zone is remembered with at most 255 sites (only so many count): many sites cost no memory
        RecordStore wide(false);
        KindStore &w = *wide.kinds();
        w.groupsPerTarget = 1;
        const QByteArray carol = claimTarget("carol");
        const auto by = [&](const Identity &who, const QByteArray &z, int s, qint64 expires) {
            return w.putSigned(Kind::Claim, carol, sign(who, Kind::Claim, carol, claimBody("carol", z, expires)), who.publicKey(), at(s), T);
        };
        for (int s = 0; s < 255; ++s) QCOMPARE(by(*ids[0], QByteArray(32, 'x'), 100 + s, T + kH + s), Stored);
        QCOMPARE(w.sites(Kind::Claim, carol, QByteArray(32, 'x'), T), 255);
        for (int s = 0; s < 300; ++s) QCOMPARE(by(*ids[1], QByteArray(32, 'y'), 1000 + s, T + kH), Full);
        QCOMPARE(w.refusedSites(Kind::Claim, carol, QByteArray(32, 'y')), 255);
        // spec 334c62b: refused zones count for the 2 a key with the held ones
        QCOMPARE(by(*ids[1], QByteArray(32, 'z'), 2000, T + kH), Full);
        QCOMPARE(by(*ids[1], QByteArray(32, 'w'), 2001, T + kH), Rejected);   // 'y' and 'z' refused: its two
        QCOMPARE(by(*ids[2], QByteArray(32, 'w'), 2002, T + kH), Full);
    }

    // second fix round, N3: a zone that gives way to a new one is remembered as refused, and the refused zones
    // of a target stay within refusedPerTarget as on a refusal; their sites count in the bytes
    void displacedZonesTrimmed()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        k.groupsPerTarget = 1;
        k.refusedPerTarget = 2;
        const QByteArray dave = claimTarget("dave");
        for (int i = 0; i < 10; ++i) {
            const auto who = Identity::generate();
            const QByteArray body = claimBody("dave", QByteArray(32, char('a' + i)), T + kH);
            QCOMPARE(k.putSigned(Kind::Claim, dave, sign(*who, Kind::Claim, dave, body), who->publicKey(), at(200 + i), T), Stored);
            QVERIFY2(k.refusedZones(Kind::Claim, dave) <= 2, qPrintable(QString::number(i)));
        }
        QCOMPARE(k.refusedZones(Kind::Claim, dave), 2);
        QCOMPARE(k.refusedSites(Kind::Claim, dave, QByteArray(32, 'i')), 1);   // the last displaced is kept
        QCOMPARE(rs.bytes(), k.heldBytesForTests());
    }

    // hops.md 4.2 and 4.3: ANON: signer required, expires and nothing else, 4 a host and 8 a site, 64 a target;
    // returned in `anon` after `sources` of a SOURCE search, and of an ANON search
    void anonRules()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray target = randomBytes(16);
        QList<std::shared_ptr<Identity>> ids;
        for (int i = 0; i < 80; ++i) ids << Identity::generate();
        const auto put = [&](int who, const Endpoint &from, bool signer = true, const QByteArray &body = {}) {
            const QByteArray b = body.isEmpty() ? recordBody(quint64(T + kH), 30, QByteArray()).left(6) : body;
            return k.putSigned(Kind::Anon, target, sign(*ids[who], Kind::Anon, target, b), ids[who]->publicKey(), from, T, signer);
        };
        PbWriter plain;
        plain.num(1, quint64(T + kH));
        QCOMPARE(put(0, at(1), false, plain.out), Rejected);           // without signer
        QCOMPARE(put(0, at(1), true, recordBody(quint64(T + kH), 3, QByteArray())), Rejected);   // content
        QCOMPARE(put(0, at(1), true, recordBody(quint64(T + kH), 40, QByteArray())), Rejected);  // nothing else
        PbWriter late;
        late.num(1, quint64(T + 6 * kH + 1));
        QCOMPARE(put(0, at(1), true, late.out), Rejected);             // 5 h and an hour
        for (int i = 0; i < 4; ++i) QCOMPARE(put(i, at(1, 1), true, plain.out), Stored);
        QCOMPARE(put(4, at(1, 1), true, plain.out), Rejected);
        for (int i = 4; i < 8; ++i) QCOMPARE(put(i, at(1, 2), true, plain.out), Stored);
        QCOMPARE(put(8, at(1, 3), true, plain.out), Rejected);
        QCOMPARE(put(0, at(1, 1), true, plain.out), Older);
        for (int i = 8; i < 64; ++i) QCOMPARE(put(i, at(i), true, plain.out), Stored);
        QCOMPARE(put(64, at(70), true, plain.out), Full);
        // a SOURCE search: 40 sources, then the 64 node IDs: 100 together, `offset` counts both
        for (int i = 0; i < 40; ++i) QCOMPARE(rs.putSource(target, randomBytes(16), PeerRec(), {}, at(100 + i), T), Stored);
        KadAnswerMsg a;
        rs.findSources(target, 0, &a, T);
        k.findAnon(target, 0, &a, T);
        QCOMPARE(a.sources.size(), 40);
        QCOMPARE(a.anon.size(), 60 * 16);
        QVERIFY(a.more);
        KadAnswerMsg b;
        rs.findSources(target, 100, &b, T);
        k.findAnon(target, 100, &b, T);
        QCOMPARE(b.sources.size(), 0);
        QCOMPARE(b.anon.size(), 4 * 16);
        QVERIFY(!b.more);
        QSet<QByteArray> got;
        for (int i = 0; i < 64; ++i) got.insert((a.anon + b.anon).mid(i * 16, 16));
        QVERIFY(got.contains(ids[5]->nodeId()));
        QCOMPARE(got.size(), 64);
        KadAnswerMsg c;                                                // an ANON search: the anon records only (spec 334c62b)
        k.find(Kind::Anon, target, 0, &c, T);
        QCOMPARE(c.sources.size(), 0);
        QCOMPARE(c.anon.size(), 64 * 16);
        KadAnswerMsg d;                                                // and `offset` counts the anon records alone
        k.find(Kind::Anon, target, 4, &d, T);
        QCOMPARE(d.anon.size(), 60 * 16);
    }

    // hops.md 4.3: GATE: signer required, the target of signer's node ID (vectors-v1.md), 1 to 4 gates of an
    // acceptable node and an 8 B gate, a later issued replaces, 64 a host over all targets
    void gateRules()
    {
        RecordStore rs(true);                                          // a named network: private nodes acceptable
        KindStore &k = *rs.kinds();
        const auto key = sampleKey();
        const QByteArray target = hx("65c28351371c965dc864a4e0f14ef72d");
        const QByteArray node = randomBytes(16) + Endpoint::parse("10.0.0.7:4662").wire();
        const auto put = [&](const QByteArray &body, bool signer = true, const QByteArray &to = {}) {
            const QByteArray tgt = to.isEmpty() ? target : to;
            return k.putSigned(Kind::Gate, tgt, sign(*key, Kind::Gate, tgt, body), key->publicKey(), at(1), T, signer);
        };
        const GateRec g{node, QByteArray(8, 'g')};
        QCOMPARE(put(gatesBody(T + kH, 10, {g}), false), Rejected);
        QCOMPARE(put(gatesBody(T + kH, 10, {g}), true, randomBytes(16)), Rejected);
        QCOMPARE(put(gatesBody(T + kH, 10, {})), Rejected);
        QCOMPARE(put(gatesBody(T + kH, 10, {g, g, g, g, g})), Rejected);
        QCOMPARE(put(gatesBody(T + kH, 10, {GateRec{node.left(21), g.gate}})), Rejected);
        QCOMPARE(put(gatesBody(T + kH, 10, {GateRec{node, QByteArray(7, 'g')}})), Rejected);
        QCOMPARE(put(gatesBody(T + kH, 10, {GateRec{randomBytes(16) + Endpoint::parse("192.0.2.7:4662").wire(), g.gate}})), Rejected);
        QCOMPARE(put(gatesBody(T + 2 * kH + 1, 10, {g})), Rejected);   // 1 h and an hour
        QCOMPARE(rs.verified(), 0);
        QCOMPARE(put(gatesBody(T + kH, 10, {g, GateRec{randomBytes(16) + Endpoint::parse("[fd00::7]:4662").wire(), g.gate}})), Stored);
        QCOMPARE(put(gatesBody(T + 2 * kH, 10, {g})), Older);          // the same issued: not later
        QCOMPARE(put(gatesBody(T + kH, 9, {g})), Older);
        QCOMPARE(put(gatesBody(T + kH, 11, {g})), Stored);
        // spec 334c62b: `issued` at most an hour ahead; the same issued: the lower body
        QCOMPARE(put(gatesBody(T + kH, quint64(T + kH + 1), {g})), Rejected);
        const QByteArray b1 = gatesBody(T + kH, 12, {g}), b2 = gatesBody(T + kH + 1, 12, {g});
        QCOMPARE(put(qMax(b1, b2)), Stored);
        QCOMPARE(put(qMin(b1, b2)), Stored);
        QCOMPARE(put(qMax(b1, b2)), Older);
        KadAnswerMsg a;
        k.find(Kind::Gate, target, 0, &a, T);
        QVERIFY(a.gate);
        QCOMPARE(a.keys, QList<QByteArray>{key->publicKey()});
        // 64 a host over all targets
        k.gatesPerHost = 1;
        const auto other = Identity::generate();
        const QByteArray t2 = H("ed3k v1 gate", other->nodeId(), 16);
        QCOMPARE(k.putSigned(Kind::Gate, t2, sign(*other, Kind::Gate, t2, gatesBody(T + kH, 1, {g})), other->publicKey(), at(1), T, true), Rejected);
        QCOMPARE(k.putSigned(Kind::Gate, t2, sign(*other, Kind::Gate, t2, gatesBody(T + kH, 1, {g})), other->publicKey(), at(1, 2), T, true), Stored);
    }

    // live.md 5.1, pubsub.md 5, 10.3: LIVE and SUB are source records: bound to the connection, 8 a host and 32 a
    // site, a target full at 10,000, a held one renewed; 10 and 60 minutes
    void liveAndSub()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray target = randomBytes(16);
        PeerRec p;
        p.ep4 = Endpoint::parse("198.51.100.9:4662").wire();          // claimed in the other family: not acceptable
        const Pub a;
        QCOMPARE(k.putPeer(Kind::Live, target, a.from(at(1)), p, T), Rejected);
        PeerRec named;
        named.id = randomBytes(16);
        QCOMPARE(k.putPeer(Kind::Live, target, a.from(at(1)), named, T), Rejected);   // `id` must be empty
        QCOMPARE(k.putPeer(Kind::Live, target, a.from(Endpoint()), PeerRec(), T), Rejected);   // no observed address
        PeerRec relays;
        relays.relays6 = QByteArray(3 * 34, 'r');
        QCOMPARE(k.putPeer(Kind::Live, target, a.from(at(1)), relays, T), Rejected);
        QCOMPARE(k.putPeer(Kind::Live, target, a.from(at(1)), PeerRec(), T), Stored);
        KadAnswerMsg x;
        k.find(Kind::Live, target, 0, &x, T);
        QCOMPARE(x.sources.size(), 1);
        QCOMPARE(x.sources[0].id, a.id->nodeId());
        QCOMPARE(x.sources[0].ep6, at(1).wire());                     // the address it came from
        for (int i = 0; i < 7; ++i) QCOMPARE(k.putPeer(Kind::Live, target, Pub().from(at(1)), PeerRec(), T), Stored);
        QCOMPARE(k.putPeer(Kind::Live, target, Pub().from(at(1)), PeerRec(), T), Rejected);
        QCOMPARE(k.putPeer(Kind::Live, target, a.from(at(1)), PeerRec(), T), Stored);   // renewed at its host
        k.peersPerTarget = 10;
        QCOMPARE(k.putPeer(Kind::Live, target, Pub().from(at(2)), PeerRec(), T), Stored);
        QCOMPARE(k.putPeer(Kind::Live, target, Pub().from(at(3)), PeerRec(), T), Stored);
        QCOMPARE(k.putPeer(Kind::Live, target, Pub().from(at(4)), PeerRec(), T), Full);
        QCOMPARE(k.putPeer(Kind::Live, target, a.from(at(1)), PeerRec(), T + 300), Stored);
        QVERIFY(k.spill(target, int(Kind::Live), T + 599));
        QVERIFY(!k.spill(target, int(Kind::Live), T + 600));
        QVERIFY(!k.spill(target, int(Kind::Sub), T));
        const QByteArray topic = randomBytes(16);
        QCOMPARE(k.putPeer(Kind::Sub, topic, a.from(at(1)), PeerRec(), T), Stored);
        QCOMPARE(k.held(Kind::Sub, target), 0);                        // kinds apart
        rs.expire(T + 600);
        QCOMPARE(k.held(Kind::Live, target), 1);                       // the renewed one
        QCOMPARE(k.held(Kind::Sub, topic), 1);
        rs.expire(T + kH);
        QCOMPARE(k.held(Kind::Live, target), 0);
        QCOMPARE(k.held(Kind::Sub, topic), 0);
        QCOMPARE(rs.records(), 0);
        QCOMPARE(rs.bytes(), qint64(0));
        // 32 a site
        RecordStore s2(false);
        for (int i = 0; i < 32; ++i) QCOMPARE(s2.kinds()->putPeer(Kind::Sub, topic, Pub().from(at(5, i)), PeerRec(), T), Stored);
        QCOMPARE(s2.kinds()->putPeer(Kind::Sub, topic, Pub().from(at(5, 40)), PeerRec(), T), Rejected);
    }

    // friend.md 4: FRIEND: exactly 384 B, one a publisher, 8 a host and 16 a site, 32 a target; at most 32 in
    // source paging order, `more` never set
    void friendRules()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray target = randomBytes(16);
        const Pub a;
        QCOMPARE(k.putFriend(target, a.from(at(1)), QByteArray(383, 's'), T), Rejected);
        QCOMPARE(k.putFriend(target, a.from(at(1)), QByteArray(385, 's'), T), Rejected);
        QCOMPARE(k.putFriend(target, a.from(at(1)), QByteArray(384, 's'), T), Stored);
        QCOMPARE(k.putFriend(target, a.from(at(1)), QByteArray(384, 't'), T), Stored);   // a new one replaces the old
        QCOMPARE(k.held(Kind::Friend, target), 1);
        // 4 a host and 8 a site per target (friend.md, spec 334c62b)
        for (int i = 0; i < 3; ++i) QCOMPARE(k.putFriend(target, Pub().from(at(1)), QByteArray(384, 'f'), T), Stored);
        QCOMPARE(k.putFriend(target, Pub().from(at(1)), QByteArray(384, 'f'), T), Rejected);
        for (int i = 0; i < 4; ++i) QCOMPARE(k.putFriend(target, Pub().from(at(1, 2)), QByteArray(384, 'f'), T), Stored);
        QCOMPARE(k.putFriend(target, Pub().from(at(1, 3)), QByteArray(384, 'f'), T), Rejected);
        for (int i = 0; i < 24; ++i) QCOMPARE(k.putFriend(target, Pub().from(at(10 + i)), QByteArray(384, 'f'), T), Stored);
        QCOMPARE(k.putFriend(target, Pub().from(at(60)), QByteArray(384, 'f'), T), Full);
        k.friendsPerTarget = 40;
        QList<Pub> more;
        for (int i = 0; i < 4; ++i) {
            more << Pub();
            QCOMPARE(k.putFriend(target, more.last().from(at(40 + i)), QByteArray(384, 'f'), T), Stored);
        }
        const QByteArray salt = randomBytes(32);
        rs.setPageSaltForTests(salt);
        KadAnswerMsg x;
        k.find(Kind::Friend, target, 0, &x, T);
        QCOMPARE(x.friends.size(), 32);
        QVERIFY(!x.more);
        KadAnswerMsg y;
        k.find(Kind::Friend, target, 32, &y, T);
        QCOMPARE(y.friends.size(), 4);
        rs.expire(T + 5 * kH);
        QCOMPARE(k.held(Kind::Friend, target), 0);
    }

    // mail.md 4: MAIL: exactly 1,024 B; the same bytes STORED before every limit, counted once; 256 a host and 512 a
    // site per target, 4,096 and 16,384 over all targets, 4,096 a target; arrival order, mail_epoch, 8 days for all
    void mailRules()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray target = randomBytes(16);
        KadAnswerMsg none;
        k.find(Kind::Mail, target, 0, &none, T);
        QCOMPARE(none.mailEpoch, 0ull);
        QCOMPARE(k.putMail(target, QByteArray(1023, 'm'), at(1), T), Rejected);
        QCOMPARE(k.putMail(target, QByteArray(1025, 'm'), at(1), T), Rejected);
        QList<QByteArray> sent;
        for (int i = 0; i < 256; ++i) {
            sent << randomBytes(1024);
            QCOMPARE(k.putMail(target, sent.last(), at(1), T + i), Stored);
        }
        QCOMPARE(k.putMail(target, randomBytes(1024), at(1), T), Rejected);   // the 257th of the host
        const int records = rs.records();
        QCOMPARE(k.putMail(target, sent[3], at(1), T), Stored);       // the same bytes: STORED, nothing changes
        QCOMPARE(rs.records(), records);
        KadAnswerMsg a;
        k.find(Kind::Mail, target, 0, &a, T);
        QCOMPARE(a.mail, sent);                                        // in order of arrival
        QVERIFY(a.mailEpoch != 0);
        QVERIFY(!a.more);
        for (int i = 0; i < 256; ++i) QCOMPARE(k.putMail(target, randomBytes(1024), at(1, 2 + i % 2), T + 7 * kD), Stored);
        QCOMPARE(k.putMail(target, randomBytes(1024), at(1, 4), T), Rejected);   // the 513th of the site
        k.mailPerTarget = 600;
        for (int i = 0; i < 88; ++i) QCOMPARE(k.putMail(target, randomBytes(1024), at(2 + i), T), Stored);
        QCOMPARE(k.putMail(target, randomBytes(1024), at(99), T), Full);
        QVERIFY(k.spill(target, int(Kind::Mail), T + 8 * kD - 1));
        KadAnswerMsg b, c;
        k.find(Kind::Mail, target, 0, &b, T);
        QCOMPARE(b.mail.size(), 256);
        QVERIFY(b.more);
        k.find(Kind::Mail, target, 512, &c, T);
        QCOMPARE(c.mail.size(), 600 - 512);
        QVERIFY(!c.more);
        QCOMPARE(c.mailEpoch, a.mailEpoch);
        // each record ends 8 days after its own arrival (mail.md, spec 334c62b); the epoch changes when one goes
        rs.expire(T + 8 * kD + 255);
        QCOMPARE(k.held(Kind::Mail, target), 256);                    // those of day 7
        KadAnswerMsg e;
        k.find(Kind::Mail, target, 0, &e, T + 8 * kD + 255);
        QVERIFY(e.mailEpoch != a.mailEpoch && e.mailEpoch);
        rs.expire(T + 15 * kD);
        QCOMPARE(k.held(Kind::Mail, target), 0);
        QCOMPARE(rs.records(), 0);
        QCOMPARE(k.putMail(target, sent[0], at(1), T + 15 * kD), Stored);   // held anew: a new epoch
        KadAnswerMsg d;
        k.find(Kind::Mail, target, 0, &d, T + 15 * kD);
        QCOMPARE(d.mail.size(), 1);
        QVERIFY(d.mailEpoch != a.mailEpoch && d.mailEpoch != e.mailEpoch && d.mailEpoch);
        // over all targets
        RecordStore s2(false);
        s2.kinds()->mailPerHost = 3;
        for (int i = 0; i < 3; ++i) QCOMPARE(s2.kinds()->putMail(randomBytes(16), randomBytes(1024), at(1), T), Stored);
        QCOMPARE(s2.kinds()->putMail(randomBytes(16), randomBytes(1024), at(1), T), Rejected);
        s2.kinds()->mailPerSite = 4;
        QCOMPARE(s2.kinds()->putMail(randomBytes(16), randomBytes(1024), at(1, 2), T), Stored);
        QCOMPARE(s2.kinds()->putMail(randomBytes(16), randomBytes(1024), at(1, 3), T), Rejected);
    }

    // proxy.md 9: PROXY: source and ad, the ad's checks, signed under the connection's key; one a publisher, a later
    // expires newer; 4 a host and 8 a site; the site-fair full target; sources and proxies paged as sources
    void proxyRules()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const QByteArray host = "example.com", target = H("ed3k v1 proxy", host, 16);
        QCOMPARE(target.toHex(), QByteArray("5237c9f9b9485e7fe17dbc339f4841fe"));
        const Pub a;
        const auto put = [&](const Pub &p, const SignedMsg &ad, const Endpoint &from = at(1), qint64 t = T) { return k.putAd(Kind::Proxy, target, p.from(from), PeerRec(), ad, t); };
        QCOMPARE(put(a, proxyAd(*a.id, "example.org", T + kH, target)), Rejected);   // another host
        QCOMPARE(k.putAd(Kind::Proxy, H("ed3k v1 proxy", QByteArray(254, 'h'), 16), a.from(at(1)), PeerRec(),
                         proxyAd(*a.id, QByteArray(254, 'h'), T + kH, H("ed3k v1 proxy", QByteArray(254, 'h'), 16)), T),
                 Rejected);
        QCOMPARE(put(a, proxyAd(*a.id, host, T + 25 * kH + 1, target)), Rejected);
        PbWriter extra;
        extra.num(1, quint64(T + kH));
        extra.alwaysBytes(14, ProxyAdRec{"example.com", 1, 0, 0, false}.encode());
        extra.alwaysBytes(30, "x");
        QCOMPARE(put(a, sign(*a.id, Kind::Proxy, target, extra.out)), Rejected);   // no other field from 2 on
        const auto stranger = Identity::generate();
        QCOMPARE(put(a, proxyAd(*stranger, host, T + kH, target)), Rejected);   // not the connection's key
        PeerRec bad;
        bad.id = a.id->nodeId();
        QCOMPARE(k.putAd(Kind::Proxy, target, a.from(at(1)), bad, proxyAd(*a.id, host, T + kH, target), T), Rejected);
        QCOMPARE(put(a, proxyAd(*a.id, host, T + kH, target)), Stored);
        QCOMPARE(put(a, proxyAd(*a.id, host, T + kH, target)), Older);
        QCOMPARE(put(a, proxyAd(*a.id, host, T + 2 * kH, target), at(1), T + 5), Stored);   // renewed after the others below
        // 4 a host, 8 a site
        for (int i = 0; i < 3; ++i) { const Pub p; QCOMPARE(put(p, proxyAd(*p.id, host, T + kH, target)), Stored); }
        { const Pub p; QCOMPARE(put(p, proxyAd(*p.id, host, T + kH, target)), Rejected); }
        for (int i = 0; i < 4; ++i) { const Pub p; QCOMPARE(put(p, proxyAd(*p.id, host, T + kH, target), at(1, 2)), Stored); }
        { const Pub p; QCOMPARE(put(p, proxyAd(*p.id, host, T + kH, target), at(1, 3)), Rejected); }
        // full at 10: site 1 holds 8, site 2 one, site 3 one
        k.adsPerTarget = 10;
        { const Pub p; QCOMPARE(put(p, proxyAd(*p.id, host, T + kH, target), at(2)), Stored); }
        { const Pub p; QCOMPARE(put(p, proxyAd(*p.id, host, T + kH, target), at(3), T + 10), Stored); }
        // a further publisher of site 4 (none held) takes the least fresh of site 1, the site holding most
        const Pub late;
        QCOMPARE(put(late, proxyAd(*late.id, host, T + kH, target), at(4), T + 20), Stored);
        QCOMPARE(k.held(Kind::Proxy, target), 10);
        KadAnswerMsg x;
        k.find(Kind::Proxy, target, 0, &x, T + 20);
        QCOMPARE(x.sources.size(), 10);
        QCOMPARE(x.proxies.size(), 10);
        bool aHeld = false;
        for (const PeerRec &p : std::as_const(x.sources)) aHeld = aHeld || p.id == a.id->nodeId();
        QVERIFY(aHeld);                                                // a renewed later than the others of its site
        for (int i = 0; i < 10; ++i) QCOMPARE(nodeIdOf(x.keys[int(x.proxies[i].key)]), x.sources[i].id);
        // from site 1 (7 now, the most): FULL, and a held one renewed
        { const Pub p; QCOMPARE(put(p, proxyAd(*p.id, host, T + kH, target), at(1, 5)), Full); }
        QVERIFY(k.spill(target, int(Kind::Proxy), T));
        QCOMPARE(put(a, proxyAd(*a.id, host, T + 3 * kH, target)), Stored);
        // sites even at one each: FULL from a site that holds one; a site holding none takes a place
        RecordStore even(false);
        even.kinds()->adsPerTarget = 2;
        for (int i = 0; i < 2; ++i) { const Pub p; QCOMPARE(even.kinds()->putAd(Kind::Proxy, target, p.from(at(i)), PeerRec(), proxyAd(*p.id, host, T + kH, target), T), Stored); }
        { const Pub p; QCOMPARE(even.kinds()->putAd(Kind::Proxy, target, p.from(at(0, 2)), PeerRec(), proxyAd(*p.id, host, T + kH, target), T), Full); }
        { const Pub p; QCOMPARE(even.kinds()->putAd(Kind::Proxy, target, p.from(at(9)), PeerRec(), proxyAd(*p.id, host, T + kH, target), T), Stored); }
        // spec 334c62b: of the sites holding most, the one with the lowest H(page, salt || site) gives its record
        RecordStore tie(false);
        const QByteArray salt = randomBytes(32);
        tie.setPageSaltForTests(salt);
        tie.kinds()->adsPerTarget = 2;
        const Pub p0, p1;
        QCOMPARE(tie.kinds()->putAd(Kind::Proxy, target, p0.from(at(0)), PeerRec(), proxyAd(*p0.id, host, T + kH, target), T + 1), Stored);
        QCOMPARE(tie.kinds()->putAd(Kind::Proxy, target, p1.from(at(1)), PeerRec(), proxyAd(*p1.id, host, T + kH, target), T), Stored);
        const auto pg = [&](const Endpoint &e) { return H("ed3k v1 page", salt + groupKey(e, Group::Site), 16); };
        const Pub p2;
        QCOMPARE(tie.kinds()->putAd(Kind::Proxy, target, p2.from(at(9)), PeerRec(), proxyAd(*p2.id, host, T + kH, target), T + 2), Stored);
        const QSet<QByteArray> left = tie.kinds()->heldKeysForTests(Kind::Proxy, target);
        const Pub &stays = pg(at(0)) < pg(at(1)) ? p1 : p0;
        QCOMPARE(left.size(), 2);
        QVERIFY(left.contains(stays.id->publicKey()) || left.contains(stays.id->nodeId()));
        // over all targets: 64 a host, 256 a site (proxy.md 9, ip-diversity 2.4)
        RecordStore all(false);
        KindStore &w = *all.kinds();
        w.proxiesPerHost = 2;
        w.proxiesPerSite = 3;
        const auto ad = [&](int n, const Endpoint &from) {
            const QByteArray h = QByteArray("h") + QByteArray::number(n) + ".example", to = H("ed3k v1 proxy", h, 16);
            const Pub p;
            return w.putAd(Kind::Proxy, to, p.from(from), PeerRec(), proxyAd(*p.id, h, T + kH, to), T);
        };
        QCOMPARE(ad(1, at(1)), Stored);
        QCOMPARE(ad(2, at(1)), Stored);
        QCOMPARE(ad(3, at(1)), Rejected);
        QCOMPARE(ad(4, at(1, 2)), Stored);
        QCOMPARE(ad(5, at(1, 3)), Rejected);
    }

    // service.md 1 and 5.1 with the vectors: SVC: the ad of the sample provider at its shard; grammar, unit, pay
    // with price and pay_url, the URL, info and offer, 5 h and an hour
    void serviceRules()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const auto provider = sampleKey();
        const KindStore::From from{provider->nodeId(), provider->publicKey(), at(1)};
        const QByteArray target = hx("cc298f6b2818804d98128a444f76785c");
        SignedMsg v;
        QVERIFY(v.parse(hx("0a2708d0f5b6d6067a1f0a0d6a736f6e7270632f6574684031100118d00f200828013008580170a0011a44080112404f"
                           "acede946684786a80d13e6bdc39ffc0403bc543248d1560ce1060db14feb1d06887c40b6c34dcfcf21697d1b336c702b"
                           "b8e90daa83347d1bb278691266fb0f")));
        QCOMPARE(k.putAd(Kind::Svc, hx("b2dc533af1e7002f5e9cb96b499c82e4"), from, PeerRec(), v, T), Rejected);   // shard 0: not its own
        QCOMPARE(k.putAd(Kind::Svc, target, from, PeerRec(), v, T), Stored);
        const auto ad = [&](const std::function<void(ServiceAdRec &)> &f, qint64 expires = T + kH) {
            ServiceAdRec s;
            s.svc = "jsonrpc/eth@1";
            s.unit = 1;
            f(s);
            const QByteArray to = H("ed3k v1 service", s.svc.toUtf8() + char(quint8(from.id[0]) % 8), 16);
            return qMakePair(to, sign(*provider, Kind::Svc, to, recordBody(quint64(expires), 15, s.encode())));
        };
        const auto put = [&](const QPair<QByteArray, SignedMsg> &x) { return k.putAd(Kind::Svc, x.first, from, PeerRec(), x.second, T); };
        for (const char *bad : {"jsonrpc", "Jsonrpc/eth", "jsonrpc/", "/eth", "a/b@", "a/b@c@d", "a/b/c", "x/", "http/llm chat"})
            QCOMPARE(put(ad([bad](ServiceAdRec &s) { s.svc = QString::fromLatin1(bad); })), Rejected);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "a/" + QString(63, 'b'); })), Rejected);   // 65 B
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "a/b"; })), Stored);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "pipe/ws-1.x@v-2"; })), Stored);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.unit = 0; })), Rejected);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.unit = 5; })), Rejected);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "c/d"; s.unit = 4; })), Stored);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "e/f"; s.pay = 1; })), Rejected);   // CREDIT without price
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "e/f"; s.pay = 1; s.price = 0; })), Stored);   // present at 0
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "g/h"; s.pay = 2; })), Rejected);   // BALANCE without pay_url
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "g/h"; s.pay = 2; s.payUrl = "http://pay.example/x"; })), Rejected);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "g/h"; s.pay = 2; s.payUrl = "https://user:pw@pay.example/x"; })), Rejected);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "g/h"; s.pay = 2; s.payUrl = "https:///x"; })), Rejected);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "g/h"; s.pay = 2; s.payUrl = "https://pay.example/" + QString(237, 'x'); })), Rejected);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "g/h"; s.pay = 2; s.payUrl = "https://pay.example/" + QString(236, 'x'); })), Stored);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "i/j"; s.info = QString(200, 'i'); s.offer = QString(185, 'o'); })), Rejected);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "i/j"; s.info = QString(200, 'i'); s.offer = QString(184, 'o'); })), Stored);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "k/l"; }, T + 6 * kH + 1)), Rejected);
        QCOMPARE(put(ad([](ServiceAdRec &s) { s.svc = "k/l"; }, T + 6 * kH)), Stored);
        KadAnswerMsg a;
        k.find(Kind::Svc, target, 0, &a, T);
        QCOMPARE(a.sources.size(), 1);
        QCOMPARE(a.services.size(), 1);
        QCOMPARE(a.services[0].body, v.body);
        QCOMPARE(a.sources[0].ep6, at(1).wire());
    }

    // 10.3: a Store answered per record in the order of its fields, those not of `kind` REJECTED; no record of `kind`:
    // MALFORMED; signer of a wrong length MALFORMED for a kind using it, ignored by the others; after the 256th
    // REJECTED; over the rate BUSY for all
    void storeRequests()
    {
        RecordStore rs(false);
        KindStore &k = *rs.kinds();
        const Pub p;
        const KindStore::From from = p.from(at(1));
        KadRequestMsg m;
        m.kind = int(Kind::Note);
        m.target = randomBytes(16);
        m.store.emplace();
        m.store->source = PeerRec();
        m.store->note = sign(*p.id, Kind::Note, m.target, noteBody(T + kH));
        m.store->members = {m.store->note.value()};
        KadAnswerMsg a;
        QVERIFY(k.answer(m, from, false, &a, T));
        QCOMPARE(a.results, QList<quint64>({quint64(Rejected), quint64(Stored), quint64(Rejected)}));
        m.store->note.reset();
        a = KadAnswerMsg();
        QVERIFY(!k.answer(m, from, false, &a, T));                     // no NOTE in it
        m.store->note = sign(*p.id, Kind::Note, m.target, noteBody(T + 2 * kH));
        m.store->signer = QByteArray(31, 's');
        QVERIFY(!k.answer(m, from, false, &a, T));
        // FRIEND ignores signer, whatever its length
        KadRequestMsg f;
        f.kind = int(Kind::Friend);
        f.target = randomBytes(16);
        f.store.emplace();
        f.store->sealed = QByteArray(384, 'x');
        f.store->signer = QByteArray(5, 's');
        a = KadAnswerMsg();
        QVERIFY(k.answer(f, from, false, &a, T));
        QCOMPARE(a.results, QList<quint64>{quint64(Stored)});
        // a signer of 32 B: checked and counted under it
        const auto other = Identity::generate();
        m.store->signer = other->publicKey();
        m.store->note = sign(*other, Kind::Note, m.target, noteBody(T + kH));
        m.store->members.clear();
        m.store->source.reset();
        a = KadAnswerMsg();
        QVERIFY(k.answer(m, from, false, &a, T));
        QCOMPARE(a.results, QList<quint64>{quint64(Stored)});
        // MAIL: the 257th record of a Store REJECTED; over the rate BUSY
        KadRequestMsg mail;
        mail.kind = int(Kind::Mail);
        mail.target = randomBytes(16);
        mail.store.emplace();
        for (int i = 0; i < 257; ++i) mail.store->mail << randomBytes(1024);
        a = KadAnswerMsg();
        QVERIFY(k.answer(mail, KindStore::From{p.id->nodeId(), p.id->publicKey(), Endpoint::parse("10.0.0.1:4662")}, false, &a, T));
        QCOMPARE(a.results.size(), 257);
        QCOMPARE(a.results.count(quint64(Stored)), 256);               // 256 a host and target
        RecordStore named(true);                                       // exempt in a named network
        a = KadAnswerMsg();
        QVERIFY(named.kinds()->answer(mail, KindStore::From{p.id->nodeId(), p.id->publicKey(), Endpoint::parse("10.0.0.1:4662")}, false, &a, T));
        QCOMPARE(a.results.count(quint64(Stored)), 256);
        QCOMPARE(a.results[256], quint64(Rejected));
        a = KadAnswerMsg();
        QVERIFY(k.answer(f, from, true, &a, T));
        QCOMPARE(a.results, QList<quint64>{quint64(BusyResult)});
        // a search reads `offset` only
        KadRequestMsg s;
        s.kind = int(Kind::Friend);
        s.target = f.target;
        s.search.emplace();
        s.search->all = {"word"};
        a = KadAnswerMsg();
        QVERIFY(k.answer(s, from, false, &a, T));
        QCOMPARE(a.friends.size(), 1);
    }

    // a router over QUIC: a NOTE signed under the connection's key and an unsigned LIVE record, stored and found; the
    // kinds are responsible kinds of a ROUTER, not declined
    void throughARouter()
    {
        Router r;
        const auto id = Identity::generate();
        auto n = leaf(id);
        QPointer<QuicConn> c = connectTo(n.get(), r.contact);
        QVERIFY(c);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        KadRequestMsg m;
        m.kind = int(Kind::Note);
        m.target = randomBytes(16);
        m.store.emplace();
        m.store->note = sign(*id, Kind::Note, m.target, noteBody(now + kH, 4, "a good copy"));
        KadAnswerMsg a;
        QCOMPARE(ask(n.get(), c, m, &a), 0);
        QVERIFY(a.responsible);
        QCOMPARE(a.results, QList<quint64>{quint64(Stored)});
        m.store->note = sign(*Identity::generate(), Kind::Note, m.target, noteBody(now + 2 * kH));
        QCOMPARE(ask(n.get(), c, m, &a), 0);
        QCOMPARE(a.results, QList<quint64>{quint64(Rejected)});         // not under the connection's key
        KadRequestMsg find;
        find.kind = int(Kind::Note);
        find.target = m.target;
        find.search.emplace();
        QCOMPARE(ask(n.get(), c, find, &a), 0);
        QCOMPARE(a.notes.size(), 1);
        QCOMPARE(a.keys, QList<QByteArray>{id->publicKey()});
        QVERIFY(signatureValid(a.notes[0], Kind::Note, m.target, a.keys[0]));
        // LIVE: bound to the connection
        KadRequestMsg live;
        live.kind = int(Kind::Live);
        live.target = randomBytes(16);
        live.store.emplace();
        live.store->source = PeerRec();
        QCOMPARE(ask(n.get(), c, live, &a), 0);
        QCOMPARE(a.results, QList<quint64>{quint64(Stored)});
        live.store.reset();
        live.search.emplace();
        QCOMPARE(ask(n.get(), c, live, &a), 0);
        QCOMPARE(a.sources.size(), 1);
        QCOMPARE(a.sources[0].id, id->nodeId());
        QCOMPARE(Endpoint::fromWire(a.sources[0].ep4).address(), QHostAddress(QHostAddress::LocalHost));   // where it came from
        QCOMPARE(a.load, 0u);
        // a Store of NOTE without a note: MALFORMED
        KadRequestMsg empty;
        empty.kind = int(Kind::Note);
        empty.target = randomBytes(16);
        empty.store.emplace();
        empty.store->files = {m.store->note.value()};
        QCOMPARE(ask(n.get(), c, empty, &a), int(Msg::Error));
        QCOMPARE(r.n->kad()->records()->kinds()->held(Kind::Note, m.target), 1);
    }

    // 10.3 "Declining": a whole kind only by the operator's choice, DECLINED per record; the other kinds stored
    void declinedByConfiguration()
    {
        Router r({int(Kind::Alias)});
        const auto id = Identity::generate();
        auto n = leaf(id);
        QPointer<QuicConn> c = connectTo(n.get(), r.contact);
        QVERIFY(c);
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        KadRequestMsg m;
        m.kind = int(Kind::Alias);
        m.target = aliasTarget("ed2k", "abc");
        m.store.emplace();
        m.store->aliases = {sign(*id, Kind::Alias, m.target, aliasBody("ed2k", "abc", QByteArray(32, 'r'), now + kH))};
        KadAnswerMsg a;
        QCOMPARE(ask(n.get(), c, m, &a), 0);
        QVERIFY(a.responsible);
        QCOMPARE(a.results, QList<quint64>{quint64(Declined)});
        KadRequestMsg f;
        f.kind = int(Kind::Friend);
        f.target = randomBytes(16);
        f.store.emplace();
        f.store->sealed = QByteArray(384, 'f');
        QCOMPARE(ask(n.get(), c, f, &a), 0);
        QCOMPARE(a.results, QList<quint64>{quint64(Stored)});
        f.store.reset();
        f.search.emplace();
        QCOMPARE(ask(n.get(), c, f, &a), 0);
        QCOMPARE(a.friends.size(), 1);
        // a router as shipped stores ALIAS
        Router plain;
        c = connectTo(n.get(), plain.contact);
        QVERIFY(c);
        QCOMPARE(ask(n.get(), c, m, &a), 0);
        QCOMPARE(a.results, QList<quint64>{quint64(Stored)});
    }
};

QTEST_GUILESS_MAIN(TstEd3kKinds)
#include "tst_ed3k_kinds.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_node.h"

#include <QtCore/QRandomGenerator>
#include <QtNetwork/QUdpSocket>
#include <limits>

#include "ed3k_kad.h"

namespace mx::ed3k {

namespace {
constexpr qint64 kMin = 60 * 1000, kHour = 60 * kMin;
// reach tests one forwarder A may ask of us as B in a minute: 4 per host (9.3, spec 334c62b; it was 20 here) and
// 15 per site, so the hosts of one /24 asking in turn do not make us a prober for many (review of ce6f946)
constexpr int kProbeAsksPerHost = 4, kProbeAsksPerSite = 15;
constexpr int kProbesInAll = 60, kProbesPerSite = 15;   // PROBEs we send a minute, in all and to one site

// how many of the times in l lie within the last `ms`; older ones are removed
int recent(QList<qint64> *l, qint64 now, qint64 ms)
{
    l->removeIf([&](qint64 t) { return now - t > ms; });
    return int(l->size());
}
} // namespace

qint64 Node::now()
{
    static QElapsedTimer t = [] { QElapsedTimer x; x.start(); return x; }();
    if (s_frozenAt >= 0) return s_frozenAt;
    return t.elapsed() + 24 * kHour + s_nowShift;   // never near 0, so "0 = never" stays far away
}

// ---------------------------------------------------------------- addresses of a peer
PeerAddr PeerAddr::from(const PeerRec &p, bool named)
{
    PeerAddr a;
    a.id = p.id;
    // a Peer with an endpoint or relay that is not acceptable is dropped whole (10.3)
    const Endpoint e = Endpoint::fromWire(p.ep4);
    if (!p.ep4.isEmpty() && !acceptable(e, named)) return {};
    a.ep = e;
    QList<Contact> r;
    if (!parseContacts(p.relays4, false, &r, 3) || r.size() > 2) return {};
    for (const Contact &c : std::as_const(r)) {
        if (!acceptable(c.ep, named)) return {};
        a.relays << c;
    }
    return a;
}

PeerRec PeerAddr::rec() const
{
    PeerRec p;
    p.ep4 = ep.v4() ? ep.wire() : QByteArray();
    p.relays4 = packContacts(relays, false);
    return p;
}

// ---------------------------------------------------------------- an exchange
Exchange::Exchange(QuicStream *s, QObject *parent) : QObject(parent), m_s(s) {}

void Exchange::send(Msg type, const QByteArray &body, bool finish) { sendFrame(frame(type, body), finish); }

void Exchange::sendFrame(const QByteArray &f, bool finish)
{
    if (!m_s) return;
    if (m_hold) return m_held.append({f, finish, 0});
    m_s->write(f, finish);
}

void Exchange::holdFrames(bool hold)
{
    m_hold = hold;
    if (hold) return;
    const auto held = std::exchange(m_held, {});
    for (const Held &f : held) {
        if (!m_s) break;
        m_s->write(f.frame, f.finish);
        if (f.mark) m_markEnds.insert(f.mark, m_s->written());
    }
    pruneMarks();
}

void Exchange::pruneMarks()
{
    // marks and their ends ascend: drop those the peer acknowledged
    const qint64 acked = m_s ? m_s->acked() : 0;
    while (!m_markEnds.isEmpty() && m_markEnds.first() <= acked) {
        m_ackedMark = m_markEnds.firstKey();
        m_markEnds.erase(m_markEnds.begin());
    }
}

int Exchange::markLast()
{
    pruneMarks();
    if (!m_hold || m_held.isEmpty()) return 0;
    if (!m_held.last().mark) m_held.last().mark = ++m_marks;
    return m_held.last().mark;
}

void Exchange::error(Err code, quint32 retryAfter)
{
    ErrorMsg e;
    e.code = code;
    e.retryAfter = retryAfter;
    send(Msg::Error, e.encode(), true);
    if (code == Err::Malformed && m_s && m_s->conn()) m_s->conn()->malformedAnswered();
}

// ---------------------------------------------------------------- the node
Node::Node(std::shared_ptr<Identity> id, const Options &o, QObject *parent)
    : QObject(parent), m_opt(o), m_quic(new QuicEndpoint(std::move(id), o.network, this)), m_kad(new Kad(this))
{
    connect(m_quic, &QuicEndpoint::incoming, this, [this](QuicConn *c) {
        const QByteArray host = groupKey(c->remote(), Group::Host);
        const bool exempt = named() && isPrivate(c->remote());
        if (m_down || banned(c->peerId())) {
            c->close(CloseDenied);
            return;
        }
        if (m_rate.add("n" + c->peerId(), now()) > 10) {
            ban(c->peerId(), 24 * 3600);
            return c->close(CloseDenied);
        }
        const qint64 fromHost = m_rate.add("c" + host, now());
        QList<Endpoint> open;
        for (const Session &s : std::as_const(m_sessions))
            if (s.conn) open << s.conn->remote();
        if (!exempt && (fromHost > 30 || openLimitReached(open, c->remote(), named()) || m_sessions.size() > 2000)) {
            c->close(CloseBusy);
            return;
        }
        ++m_incoming;
        if (now() - m_sentTo.value(host, 0) > kHour) {           // came without our asking: we can be reached
            m_unasked.insert(groupKey(c->remote(), Group::Site), now());
            reclassify();
        }
        addConn(c);
        if (const auto by = m_introduced.take(c->peerId()); by.second && now() - by.second < kMin) m_sessions[c].helper = by.first;   // [maps-1]
    });
    connect(m_quic, &QuicEndpoint::probe, this, [this](quint64 nonce, const Endpoint &from) {
        if (m_dropProbes) return;
        if (m_testNonces.value(nonce, 0) > now()) {
            m_testNonces.remove(nonce);
            if (now() - m_sentTo.value(groupKey(from, Group::Host), 0) > kHour) {
                m_probed.insert(m_testSites.take(nonce), now());
                m_testsWithoutProbe = 0;
                if (nat() != NatOpen) m_nextTest = 0;             // the second test, of another peer, at once
                reclassify();
            }
            return;
        }
        emit probeSeen(nonce, from);
    });
    // 10.2: any datagram that unmasks from an acceptable address shows the network works
    m_quic->unmasked = [this](const Endpoint &from) { if (acceptable(from, named())) m_kad->heard(); };
    connect(&m_sweep, &QTimer::timeout, this, &Node::sweep);
}

Node::~Node() { shutdown(); }

QString Node::utf8Prefix(const QString &s, int bytes)
{
    QString t = s;
    while (t.toUtf8().size() > bytes) t.chop(t.size() > 1 && t.back().isLowSurrogate() ? 2 : 1);
    return t;
}

bool Node::openLimitReached(const QList<Endpoint> &open, const Endpoint &from, bool namedNetwork)
{
    if (namedNetwork && isPrivate(from)) return false;
    const QByteArray host = groupKey(from, Group::Host), site = groupKey(from, Group::Site);
    int h = 0, s = 0;
    for (const Endpoint &e : open) {
        h += groupKey(e, Group::Host) == host;
        s += groupKey(e, Group::Site) == site;
    }
    return h >= 64 || s >= 256;
}

void Node::start(QUdpSocket *s)
{
    m_quic->setSocket(s);
    const Endpoint local = Endpoint::from(s->localAddress(), s->localPort());
    if (named() && isPrivate(local)) m_adopted = local;
    m_nextTest = now() + 20000;
    m_startedAt = now();
    m_sweep.start(2000);
    m_kad->start();
}

void Node::shutdown()
{
    if (m_down) return;
    m_down = true;
    *m_live = false;                                           // [hot-603] the requests on their way answer nobody
    m_sweep.stop();
    m_kad->stop();                                             // its lookups end without calling back
    const auto conns = m_sessions.keys();
    for (QuicConn *c : conns) c->close(CloseNormal);
}

const Node::Session *Node::session(QuicConn *c) const
{
    const auto it = m_sessions.constFind(c);
    return it == m_sessions.constEnd() ? nullptr : &*it;
}

QuicConn *Node::connectionTo(const QByteArray &peer, bool dialledOnly) const
{
    const Session *best = nullptr;
    for (const Session &s : m_sessions) {
        if (!s.conn || !s.conn->isReady() || !s.helloDone || s.conn->peerId() != peer || (dialledOnly && !s.conn->weDialled())) continue;
        if (!best) { best = &s; continue; }
        // two connections: the one whose opener has the lower ID stays; of one opener the newer
        if (best->conn->weDialled() == s.conn->weDialled()) { if (s.since > best->since) best = &s; }
        else if (s.conn->weDialled() == (id() < peer)) best = &s;
    }
    return best ? best->conn.data() : nullptr;
}

void Node::touch(QuicConn *c)
{
    const auto it = m_sessions.find(c);
    if (it != m_sessions.end()) it->lastUse = now();
}

void Node::addConn(QuicConn *c)
{
    Session s;
    s.conn = c;
    s.since = s.lastUse = now();
    m_sessions.insert(c, s);
    connect(c, &QuicConn::closed, this, [this, c] {
        const bool relay = m_sessions.value(c).relayForUs;
        m_sessions.remove(c);
        m_early.remove(c);
        if (relay && !m_down) {
            emit addressChanged();
            wantRelays();
        }
    });
    connect(c, &QuicConn::newStream, this, [this, c](QuicStream *q) { onStream(c, q); });
    const auto hello = [this, c] {
        QuicStream *q = c->openStream();
        if (!q) return c->close(CloseProtocol);
        auto *x = new Exchange(q, q);
        x->send(Msg::Hello, ownHello(c).encode(), true);
        connect(q, &QuicStream::readyRead, x, [this, c, q, x] {
            x->reader.feed(q->readAll());
            int type = 0;
            QByteArray body;
            const auto r = x->reader.next(&type, &body);
            if (r == FrameReader::NeedMore && !q->atEnd()) return;
            HelloMsg h;
            if (r != FrameReader::Frame || type != int(Msg::Hello) || !h.parse(body)) return c->close(CloseProtocol);
            QObject::disconnect(q, nullptr, x, nullptr);
            helloReceived(c, h);
        });
    };
    if (c->weDialled()) {
        m_sentTo.insert(groupKey(c->remote(), Group::Host), now());
        connect(c, &QuicConn::ready, this, [this, c, hello] {
            if (banned(c->peerId())) return c->close(CloseDenied);
            hello();
        });
    }
    // 5.5: closed with PROTOCOL without the peer's Hello within 30 s of the handshake (third audit: counted from
    // the handshake's end, not from the dial)
    // [ed3k-12] not a queue wait: second() does not scale it (a test at 5 ms a second closed a slow machine's
    // connections 150 ms after the handshake)
    const auto deadline = [this, c] {
        QTimer::singleShot(int(s_helloWaitMs), c, [this, c] {
            const Session *x = session(c);
            if (x && !x->helloDone) c->close(CloseProtocol);
        });
    };
    if (c->isReady()) deadline();
    else connect(c, &QuicConn::ready, this, deadline, Qt::SingleShotConnection);
}

HelloMsg Node::ownHello(QuicConn *c) const
{
    HelloMsg h;
    h.caps = m_opt.indexNode ? quint64(CapIndex) : 0;
    if (actsAsRouter()) h.caps |= CapRouter;
    // RELAY while relaying is offered and a slot is free (9.4); a ROUTER MUST set it then
    if ((m_opt.indexNode || actsAsRouter()) && relayRoom()) h.caps |= CapRelay;
    h.agent = utf8Prefix(m_opt.agent, 64);                     // at most 64 bytes, whole characters
    h.observed = c->remote().wire();
    const Endpoint e = ownEndpoint();
    if (e.v4()) h.ep4 = e.wire();
    h.nat = quint32(nat());
    return h;
}

void Node::helloReceived(QuicConn *c, const HelloMsg &h)
{
    const auto it = m_sessions.find(c);
    if (it == m_sessions.end() || it->helloDone) return;
    it->hello = h;
    it->helloDone = true;
    it->lastUse = now();
    // 4.6 (spec 334c62b): an opener holding two connections to one peer (a dial race across addresses) closes the
    // losing duplicate, the later one, with CLOSED at once
    if (c->weDialled())
        for (const Session &s : std::as_const(m_sessions))
            if (s.conn && s.conn != c && s.helloDone && s.conn->isReady() && s.conn->weDialled() && s.conn->peerId() == c->peerId())
                return c->close(CloseNormal);
    observe(c, Endpoint::fromWire(h.observed));
    m_kad->onSession(c, h);
    const QPointer<QuicConn> alive(c);
    emit sessionReady(c);
    if (!alive) return;
    const auto waiting = m_early.take(c);
    for (const QPointer<Exchange> &x : waiting)
        if (x && x->stream()) emit x->stream()->readyRead();
}

void Node::onStream(QuicConn *c, QuicStream *q)
{
    auto *x = new Exchange(q, q);
    touch(c);
    auto *late = new QTimer(x);
    late->setSingleShot(true);
    connect(late, &QTimer::timeout, q, &QuicStream::reset);
    late->start(30000);                                       // a request arrives whole within 30 s
    connect(q, &QuicStream::readyRead, x, [this, c, q, x, late] {
        x->reader.feed(q->readAll());
        const Session *s = session(c);
        if (!s) return;
        const bool helloStream = !c->weDialled() && q->id() == 0;
        if (!s->helloDone && !helloStream) {
            auto &l = m_early[c];
            if (!l.contains(x)) l << x;
            return;
        }
        int type = 0;
        QByteArray body;
        switch (x->reader.next(&type, &body)) {
        case FrameReader::NeedMore:
            if (!q->atEnd()) return;
            switch (x->reader.ended()) {
            case FrameReader::BadHeader: return c->close(CloseProtocol);     // the exchange ended inside a header
            case FrameReader::Malformed:                                     // a body longer than what is left
                QObject::disconnect(q, nullptr, x, nullptr);
                return x->error(Err::Malformed);
            default: return q->reset();                                      // nothing: the exchange failed
            }
        case FrameReader::BadHeader:
            return c->close(CloseProtocol);
        case FrameReader::Malformed:
            QObject::disconnect(q, nullptr, x, nullptr);
            return x->error(Err::Malformed);
        case FrameReader::Unsupported:
            QObject::disconnect(q, nullptr, x, nullptr);
            return x->error(Err::Unsupported);
        case FrameReader::Frame:
            break;
        }
        delete late;
        QObject::disconnect(q, nullptr, x, nullptr);
        if (helloStream) {
            HelloMsg h;
            if (type != int(Msg::Hello) || !h.parse(body)) {
                x->error(Err::Malformed);
                QTimer::singleShot(1000, c, [c] { c->close(CloseProtocol); });
                return;
            }
            x->send(Msg::Hello, ownHello(c).encode(), true);
            return helloReceived(c, h);
        }
        dispatch(x, c, type, body);
    });
}

void Node::dispatch(Exchange *x, QuicConn *c, int type, const QByteArray &body)
{
    if (holdForTests && holdForTests(type, body)) {           // [hot-603] tests: the exchange stays open, unanswered
        ++m_held;
        return;
    }
    switch (Msg(type)) {
    case Msg::KadRequest: {
        KadRequestMsg m;
        if (!m.parse(body)) return x->error(Err::Malformed);
        return m_kad->answer(x, c, m);
    }
    case Msg::FileRequest:
        if (onFileRequest) return onFileRequest(x, c, body);
        return x->error(Err::NotFound);
    case Msg::Punch: {
        PunchMsg m;
        if (!m.parse(body)) return x->error(Err::Malformed);
        return onPunch(x, c, m);
    }
    case Msg::ReachTest: {
        ReachTestMsg m;
        if (!m.parse(body)) return x->error(Err::Malformed);
        return onReachTest(x, c, m);
    }
    case Msg::Relay: {
        RelayMsg m, a;
        if (!m.parse(body)) return x->error(Err::Malformed);
        Session &s = m_sessions[c];
        // a router relays while it is one; a slot it holds stays until its connection ends (9.4)
        if (m.reserve && !s.leafOfOurs && !m_opt.indexNode && !actsAsRouter()) return x->error(Err::Unsupported);
        if (m.reserve && !s.leafOfOurs) {
            // 2 per host, 4 per site, 6 per block (or half the slots if more, spec 334c62b) of the other leaves held;
            // the same leaf on another connection takes no second slot, but that connection's address is checked
            // against the others as any (9.4, spec 334c62b: it was let through before)
            int host = 0, site = 0, block = 0;
            bool again = false;
            for (const Session &o : std::as_const(m_sessions)) {
                if (!o.leafOfOurs || !o.conn) continue;
                if (o.conn->peerId() == c->peerId()) { again = true; continue; }
                host += groupKey(o.conn->remote(), Group::Host) == groupKey(c->remote(), Group::Host);
                site += groupKey(o.conn->remote(), Group::Site) == groupKey(c->remote(), Group::Site);
                block += groupKey(o.conn->remote(), Group::Block) == groupKey(c->remote(), Group::Block);
            }
            const bool exempt = named() && isPrivate(c->remote()) && m_opt.privateExempt;
            const int perBlock = qMax(6, (m_opt.indexNode ? 200 : m_opt.relaySlots) / 2);
            if ((!again && !relayRoom()) || (!exempt && (host >= 2 || site >= 4 || block >= perBlock))) return x->error(Err::Busy, 60);
        }
        s.leafOfOurs = m.reserve;
        a.ttl = m.reserve ? 30 : 0;
        return x->send(Msg::Relay, a.encode(), true);
    }
    case Msg::SlotOffer:
        if (onSlotOffer) return onSlotOffer(x, c, body);
        return x->error(Err::Denied);                         // queued nowhere
    case Msg::Hello:
        return x->error(Err::Malformed);
    default:
        return x->error(Err::Unsupported);
    }
}

void Node::request(QuicConn *c, Msg type, const QByteArray &body, int timeoutMs, const Answer &cb)
{
    if (m_down) return;                                        // [hot-603] shut down: none starts, none answers
    QuicStream *q = c && c->isReady() ? c->openStream() : nullptr;
    if (!q) {
        QTimer::singleShot(0, this, [cb, live = m_live] { if (*live) cb(-1, {}); });
        return;
    }
    touch(c);
    auto *x = new Exchange(q, q);
    auto over = std::make_shared<bool>(false);
    // [hot-603] the end of the node (its connections closed, or deleted with it) is no answer: the caller may be gone
    const auto end = [over, cb, q, live = m_live](int t, const QByteArray &b) {
        if (*over) return;
        *over = true;
        q->deleteLater();
        if (*live) cb(t, b);
    };
    connect(q, &QuicStream::failed, x, [end] { end(-1, {}); });
    // [maps-1] a Punch and a ReachTest are answered only after a third node was asked: they say nothing of this one
    const qint64 asked = type == Msg::KadRequest || type == Msg::Relay ? now() : 0;
    connect(q, &QuicStream::readyRead, x, [this, asked, end, q, x, c] {
        x->reader.feed(q->readAll());
        int t = 0;
        QByteArray b;
        switch (x->reader.next(&t, &b)) {
        case FrameReader::NeedMore:
            if (!q->atEnd()) return;
            end(-1, {});
            if (x->reader.ended() == FrameReader::BadHeader) c->close(CloseProtocol);
            return;
        case FrameReader::Frame:
            if (const auto s = m_sessions.find(c); asked && s != m_sessions.end()) s->answerMs = int(now() - asked);
            return end(t, b);
        case FrameReader::Malformed:
        case FrameReader::Unsupported: return end(-1, {});
        case FrameReader::BadHeader:
            end(-1, {});
            c->close(CloseProtocol);
            return;
        }
    });
    QTimer::singleShot(timeoutMs, x, [end] { end(-1, {}); });
    x->send(type, body, true);
}

// ---------------------------------------------------------------- our address and reachability
void Node::observe(QuicConn *c, const Endpoint &seen)
{
    if (!c->weDialled() || !isGlobalUnicast(seen) || !isGlobalUnicast(c->remote()) || !seen.v4()) return;
    addReport(c->remote(), seen);
}

void Node::addReport(const Endpoint &peer, const Endpoint &seen)
{
    m_reports.insert(groupKey(peer, Group::Site), {seen, now()});
    reclassify();
}

void Node::localSignal(bool v4)
{
    m_unreachable.clear();                                     // 9.5 "Address change": in either family
    if (!v4) return;                                           // review of 0862668, Low 2: IPv4 only here (9.2)
    m_signalAt = now();
    m_nextTest = 0;
}

void Node::reclassify()
{
    QHash<Endpoint, int> n;
    for (auto it = m_reports.begin(); it != m_reports.end();) {
        if (now() - it->at > kHour) { it = m_reports.erase(it); continue; }
        ++n[it->ep];
        ++it;
    }
    // 9.2 "Address moved": within 10 min after a local signal, the 3 newest reports, from 3 sites, naming one
    // endpoint other than the one adopted last make older reports of other endpoints stop counting
    // spec 334c62b: all 3 arrived after that signal
    // fourth fix round, 10: a symmetric node (an address has the lead, no endpoint) moves the same way when the 3
    // newest name one address, their ports varying
    if ((m_lastAdopted.isValid() || !m_lastAddress.isEmpty()) && m_signalAt && now() - m_signalAt <= 10 * kMin
        && m_reports.size() >= 3) {
        QList<qint64> times;
        for (const Report &r : std::as_const(m_reports)) times << r.at;
        std::sort(times.begin(), times.end(), std::greater<qint64>());
        const qint64 third = times[2] >= m_signalAt ? times[2] : std::numeric_limits<qint64>::max();
        QSet<QByteArray> newest, newestIps;                    // a tie at the third: all of that time count
        for (const Report &r : std::as_const(m_reports))
            if (r.at >= third) {
                newest.insert(r.ep.wire());
                newestIps.insert(r.ep.ip);
            }
        const Endpoint moved = newest.size() == 1 ? Endpoint::fromWire(*newest.cbegin()) : Endpoint();
        if (moved.isValid() && m_lastAdopted.isValid() && moved != m_lastAdopted) {
            m_reports.removeIf([&](const auto &it) { return it.value().ep != moved; });
            n.clear();
            n.insert(moved, int(m_reports.size()));
        } else if (!m_adopted.isValid() && newestIps.size() == 1 && !m_lastAddress.isEmpty()
                   && *newestIps.cbegin() != m_lastAddress) {
            const QByteArray ip = *newestIps.cbegin();
            m_reports.removeIf([&](const auto &it) { return it.value().ep.ip != ip; });
            n.clear();
            for (const Report &r : std::as_const(m_reports)) ++n[r.ep];
        }
    }
    Endpoint lead;
    int best = 0, second = 0;
    for (auto it = n.cbegin(); it != n.cend(); ++it) {
        if (it.value() > best) { second = best; best = it.value(); lead = it.key(); }
        else second = qMax(second, it.value());
    }
    if (named() && isPrivate(m_adopted)) return;
    const Endpoint was = m_adopted;
    m_adopted = best >= 3 && best >= 2 * second ? lead : Endpoint();
    // "Retention while quiet" (9.2, spec 334c62b): when its reports no longer count (a node that dialled nobody
    // for an hour), the endpoint adopted last stays until another takes the lead, it moved after a local signal,
    // or the node is offline
    if (!m_adopted.isValid() && was.isValid() && !m_kad->offline()) m_adopted = was;
    if (m_adopted.isValid()) m_lastAdopted = m_adopted;
    else {                                                     // the address with the lead, as nat() finds it
        QHash<QByteArray, int> ips;
        int top = 0, next = 0;
        QByteArray ip;
        for (const Report &r : std::as_const(m_reports)) ++ips[r.ep.ip];
        for (auto it = ips.cbegin(); it != ips.cend(); ++it) {
            if (it.value() > top) { next = top; top = it.value(); ip = it.key(); }
            else next = qMax(next, it.value());
        }
        if (top >= 3 && top >= 2 * next) m_lastAddress = ip;
    }
    if (m_adopted != was) {
        if (m_adopted.isValid()) m_unreachable.clear();       // the failure may have been our old network
        m_nextTest = 0;                                        // tested again at once (9.2)
        m_testBackoff = 30000;
        m_kad->ownAddressChanged();
        emit addressChanged();
    }
}

QuicConn *Node::dialForTests(const QByteArray &id, const Endpoint &to)
{
    QuicConn *c = m_quic->dial(id, to);
    addConn(c);
    return c;
}

int Node::closeDialledForTests(const QuicConn *keep)
{
    int closed = 0;
    for (const Session &s : std::as_const(m_sessions)) {
        if (!s.conn || !s.conn->weDialled() || s.conn == keep) continue;
        s.conn->close(CloseNormal);
        ++closed;
    }
    return closed;
}

void Node::adoptForTests(const Endpoint &e)
{
    m_adopted = e;
    if (e.isValid()) m_lastAdopted = e;
    m_kad->ownAddressChanged();
}

void Node::ageForTests(qint64 ms)
{
    for (qint64 &t : m_unasked) t -= ms;
    for (qint64 &t : m_probed) t -= ms;
    for (Report &r : m_reports) r.at -= ms;
    m_signalAt -= m_signalAt ? ms : 0;
}

bool Node::openEvidence() const
{
    const auto fresh = [](const QHash<QByteArray, qint64> &h) {
        int n = 0;
        for (qint64 t : h) n += now() - t < kHour;
        return n;
    };
    // the 60 min bound the evidence that makes a node `open`; once open it stays so until "Testing again" ends it
    // (9.2, spec 334c62b)
    if (fresh(m_unasked) >= 2 || fresh(m_probed) >= 2) m_open = true;
    return m_open;
}

Node::Nat Node::nat() const
{
    if (m_opt.assumeClosed) return NatCone;
    if (named() && isPrivate(m_adopted)) return NatOpen;      // a local network: nothing in between
    if (openEvidence()) return NatOpen;
    if (m_adopted.isValid()) return NatCone;
    QHash<QByteArray, int> ips;
    int best = 0, second = 0;
    for (const Report &r : m_reports) ++ips[r.ep.ip];
    for (int v : std::as_const(ips)) {
        if (v > best) { second = best; best = v; } else second = qMax(second, v);
    }
    return best >= 3 && best >= 2 * second ? NatSymmetric : NatUnknown;
}

Endpoint Node::ownEndpoint() const
{
    if (m_adopted.isValid() && (nat() == NatCone || !m_mapped)) return m_adopted;
    Endpoint e = m_adopted;
    if (!e.isValid()) {
        QHash<QByteArray, int> ips;
        int best = 0;
        for (const Report &r : m_reports)
            if (++ips[r.ep.ip] > best) { best = ips[r.ep.ip]; e.ip = r.ep.ip; }
        if (!best) return {};
    }
    e.port = m_mapped ? m_mapped : m_quic->port();
    return e;
}

QList<Contact> Node::relays() const
{
    QList<Contact> l;
    for (const Session &s : m_sessions)
        if (s.relayForUs && s.conn && s.conn->isReady()) l << Contact{s.conn->peerId(), s.conn->remote()};
    // [net-612] issue 61: the same two in the same order while they hold our reservations, whatever other connections
    // come and go (the order of m_sessions changes with them): our source records name them, and another list is
    // another address to the publisher, which stores every record again
    std::sort(l.begin(), l.end(), [](const Contact &a, const Contact &b) { return a.id < b.id; });
    return l.mid(0, 2);
}

PeerAddr Node::ownAddr() const
{
    PeerAddr a;
    a.ep = ownEndpoint();
    if (nat() != NatOpen) a.relays = relays();
    return a;
}

bool Node::sourceReachable() const
{
    return nat() == NatOpen || !relays().isEmpty() || !(nat() == NatSymmetric || m_testsWithoutProbe > 0);
}

void Node::recheckReachability() { m_nextTest = 0; }

void Node::askReachTest()
{
    // a peer we dialled, of a site that did not answer a test lately; of those the site asked longest ago, so
    // sites take turns and no single peer decides (9.2)
    const Session *pick = nullptr;
    for (const Session &s : std::as_const(m_sessions)) {
        if (!s.helloDone || !s.conn || !s.conn->weDialled() || !(isGlobalUnicast(s.conn->remote()) || m_opt.testAnyAddress)) continue;
        const QByteArray site = groupKey(s.conn->remote(), Group::Site);
        if (now() - m_probed.value(site, 0) < kHour) continue;
        if (!pick || m_testAsked.value(site, 0) < m_testAsked.value(groupKey(pick->conn->remote(), Group::Site), 0)) pick = &s;
    }
    if (pick) {
        const Session &s = *pick;
        const QByteArray site = groupKey(s.conn->remote(), Group::Site);
        m_testAsked.insert(site, now());
        if (m_testAsked.size() > 1000) m_testAsked.clear();
        ReachTestMsg t;
        t.nonce = QRandomGenerator::global()->generate64() | 1;
        m_testNonces.insert(t.nonce, now() + 15000);
        m_testSites.insert(t.nonce, site);
        // a router tests itself more often, so it does not claim ROUTER long after it lost an open port
        m_nextTest = now() + (actsAsRouter() ? 20 * kMin : kHour);
        request(s.conn, Msg::ReachTest, t.encode(), 10000, [this, nonce = t.nonce, asked = now()](int type, const QByteArray &b) {
            ReachTestMsg a;
            m_firstTestDone = m_firstTestDone || type != int(Msg::ReachTest) || !a.parse(b) || !a.ok;
            if (type != int(Msg::ReachTest) || !a.parse(b) || !a.ok) {
                m_testNonces.remove(nonce);                    // no PROBE comes for it
                m_testSites.remove(nonce);
                // no prober was asked: another peer after 30 s, doubling up to 60 min
                m_nextTest = qMin(m_nextTest, now() + m_testBackoff);
                m_testBackoff = qMin<qint64>(m_testBackoff * 2, kHour);
                return;
            }
            m_testBackoff = 30000;
            QTimer::singleShot(5000, this, [this, nonce, asked] {
                m_firstTestDone = true;                               // its PROBE came or not: the test is over
                if (!m_testNonces.remove(nonce)) return;              // the PROBE came
                m_testSites.remove(nonce);
                // no PROBE while open: another peer's test soon, so a second failure (no longer open) is known in
                // minutes. A node not open now waits as usual (9.2): behind a NAT it never gets a PROBE
                // 5 min (9.2, spec 334c62b; it was 1 min here)
                if (nat() == NatOpen) m_nextTest = qMin(m_nextTest, now() + 5 * kMin);
                // two in a row: no longer open, unless unasked connections arrived since the first of the two (9.2
                // "Testing again"); older ones are no evidence any more (second audit, 4). The two are always the
                // last two: at a third failure the first of them is the second test (fix round, 6)
                const qint64 since = m_testsWithoutProbe ? m_lastWithoutProbe : asked;
                m_lastWithoutProbe = asked;
                if (++m_testsWithoutProbe >= 2) {
                    m_open = false;                    // only this ends `open` (9.2, spec 334c62b)
                    m_probed.clear();
                    m_unasked.removeIf([since](const auto &it) { return it.value() < since; });
                    reclassify();
                }
            });
        });
        return;
    }
    m_nextTest = now() + 30000;
}

qint64 Node::testBackoff() const { return m_testBackoff; }

void Node::onReachTest(Exchange *x, QuicConn *c, const ReachTestMsg &t)
{
    ReachTestMsg a;
    // 9.3 step 2 (spec 334c62b): only one of target_id and target_ep, or either of a wrong length, is MALFORMED
    if (t.targetId.isEmpty() != t.targetEp.isEmpty() || (!t.targetId.isEmpty() && t.targetId.size() != 16)
        || (!t.targetEp.isEmpty() && t.targetEp.size() != 6 && t.targetEp.size() != 18))
        return x->error(Err::Malformed);
    if (!t.targetId.isEmpty()) {                               // we are B (9.3 step 3): one PROBE, if a router
        const Endpoint to = Endpoint::fromWire(t.targetEp);
        if (!actsAsRouter() || t.tcpPort || !acceptable(to, named()))
            return x->send(Msg::ReachTest, a.encode(), true);
        // the asking host first (every request counts, so one A flooding us is cut off at once); then 2 a minute
        // per target address, whichever A asks, 15 per target site (a quarter: one /24 does not take them all,
        // third fix round, L3) and 60 in all, so no A makes us a prober for many. The target, its site and the
        // total count only PROBEs sent: every key belongs to a connected host or a PROBE of this minute
        const qint64 ms = now();
        const QByteArray target = "b" + groupKey(to, Group::Host), site = "s" + groupKey(to, Group::Site);
        // the asking site counts what its hosts may still ask, so one host past its 4 takes nothing of its site's
        if (m_rate.add("a" + groupKey(c->remote(), Group::Host), ms) > kProbeAsksPerHost
            || m_rate.add("A" + groupKey(c->remote(), Group::Site), ms) > kProbeAsksPerSite || m_rate.count(target, ms) >= 2
            || m_rate.count(site, ms) >= kProbesPerSite || m_rate.count(QByteArrayLiteral("b"), ms) >= kProbesInAll)
            return x->error(Err::Busy, 60);
        m_rate.add(target, ms);
        m_rate.add(site, ms);
        m_rate.add(QByteArrayLiteral("b"), ms);
        m_quic->sendProbe(t.targetId, to, t.nonce);
        m_sentTo.insert(groupKey(to, Group::Host), now());
        ++m_probes;
        a.ok = true;
        return x->send(Msg::ReachTest, a.encode(), true);
    }
    if (t.tcpPort) return x->send(Msg::ReachTest, a.encode(), true);
    if (m_rate.add("t" + groupKey(c->remote(), Group::Host), now()) > 1 && !(named() && isPrivate(c->remote())))
        return x->error(Err::Busy, 60);
    const QList<PeerAddr> bs = m_kad->probersFor(c->peerId(), 3);
    if (bs.isEmpty()) return x->send(Msg::ReachTest, a.encode(), true);
    ReachTestMsg f;
    f.targetId = c->peerId();
    f.targetEp = c->remote().wire();
    f.nonce = t.nonce;
    forwardReachTest(x, f, bs);
}

// 9.3 step 4: one B after the other, 3 s each, until one agrees; a B declining, BUSY or silent counts as no
void Node::forwardReachTest(Exchange *x, const ReachTestMsg &f, QList<PeerAddr> bs)
{
    const QPointer<Exchange> back(x);
    if (bs.isEmpty()) {
        if (back) back->send(Msg::ReachTest, ReachTestMsg().encode(), true);
        return;
    }
    const PeerAddr b = bs.takeFirst();
    ++m_forwarded;
    const auto over = std::make_shared<bool>(false);
    const auto next = [this, back, f, bs, over](bool ok) {
        if (*over || !back) return;
        *over = true;
        if (!ok) return forwardReachTest(back, f, bs);
        ReachTestMsg out;
        out.ok = true;
        back->send(Msg::ReachTest, out.encode(), true);
    };
    QTimer::singleShot(3000, back, [next] { next(false); });
    reach(b, [this, f, next](QuicConn *r) {
        if (!r) return next(false);
        request(r, Msg::ReachTest, f.encode(), 3000, [next](int type, const QByteArray &body) {
            ReachTestMsg got;
            next(type == int(Msg::ReachTest) && got.parse(body) && got.ok);
        });
    }, 3000);
}

// ---------------------------------------------------------------- relays and hole punching
int Node::relayedLeaves() const
{
    QSet<QByteArray> leaves;
    for (const Session &s : m_sessions)
        if (s.leafOfOurs && s.conn) leaves.insert(s.conn->peerId());
    return int(leaves.size());
}

bool Node::relayRoom() const { return relayedLeaves() < (m_opt.indexNode ? 200 : m_opt.relaySlots); }

bool Node::relaysHeld() const
{
    // 9.3 (SHOULD): a node starting as `unknown` runs its first reach test before it takes relays, so it has not
    // contacted routers A could pick as B; at most 60 s after the start when no test can be asked (fourth fix
    // round, 10). Where no test runs (a named network) nothing is held
    return nat() == NatUnknown && !m_firstTestDone && (!named() || m_opt.testAnyAddress) && now() - m_startedAt < kMin;
}

void Node::wantRelays()
{
    if (nat() == NatOpen || m_down || relaysHeld()) return;
    int have = 0;
    for (const Session &s : std::as_const(m_sessions)) have += s.relayForUs;
    for (auto it = m_sessions.begin(); it != m_sessions.end() && have < 2; ++it) {
        // a relay is listed only once RELAY and nat = 1 are seen on a direct connection to it in that family (9.4,
        // spec 334c62b)
        if (!it->helloDone || it->asked || !(it->hello.caps & CapRelay) || it->hello.nat != 1 || !it->conn) continue;
        it->asked = true;
        ++have;
        RelayMsg r;
        r.reserve = true;
        const QPointer<QuicConn> c = it->conn;
        request(c, Msg::Relay, r.encode(), 10000, [this, c](int type, const QByteArray &) {
            const auto s = m_sessions.find(c);
            if (!c || s == m_sessions.end() || type != int(Msg::Relay)) return;
            s->relayForUs = true;
            emit addressChanged();
        });
    }
}

void Node::onPunch(Exchange *x, QuicConn *c, const PunchMsg &p)
{
    const auto limited = [this](const QByteArray &key, int max) { return m_rate.add("p" + key, now()) > max; };
    if (p.seen == 0) {                                         // we are asked as a relay
        ++m_punchesAsked;
        if (m_busyPunches >= 0) return x->error(Err::Busy, quint32(m_busyPunches));
        if (m_declinePunches || m_punchAnswer.isValid()) {
            PunchMsg a;
            a.peerId = p.peerId;
            a.seen = c->remote().v4() ? 1 : 2;
            if (m_punchAnswer.isValid()) a.ep4 = m_punchAnswer.wire();
            return x->send(Msg::Punch, a.encode(), true);
        }
        QuicConn *leaf = nullptr;
        for (const Session &s : std::as_const(m_sessions))
            if (s.leafOfOurs && s.conn && s.conn->peerId() == p.peerId) leaf = s.conn;
        // 9.5 "Who may ask": a node offering no relay service (9.4: no index node, no ROUTER now, a closed router
        // too) answers UNSUPPORTED; a slot it still holds is served; NOT_FOUND only from a relay (second audit, 10)
        if (!leaf && !m_opt.indexNode && !actsAsRouter()) return x->error(Err::Unsupported);
        if (!leaf) return x->error(Err::NotFound);
        if (limited("l" + p.peerId, 30) || limited("i" + p.peerId + groupKey(c->remote(), Group::Host), 3))
            return x->error(Err::Busy, 60);
        PunchMsg f = p;
        f.peerId = c->peerId();
        if (!p.ep4.isEmpty() && c->remote().v4()) f.ep4 = c->remote().wire();
        f.seen = c->remote().v4() ? 1 : 2;
        const QPointer<Exchange> back(x);
        const Endpoint leafEp = leaf->remote();
        request(leaf, Msg::Punch, f.encode(), 5000, [back, leafEp, t = p.peerId](int type, const QByteArray &body) {
            if (!back) return;
            PunchMsg a;
            if (type == int(Msg::Error)) return back->send(Msg::Error, body, true);
            if (type != int(Msg::Punch) || !a.parse(body)) return back->error(Err::Busy);
            a.peerId = t;
            if (!a.ep4.isEmpty() && leafEp.v4()) a.ep4 = leafEp.wire();
            a.seen = leafEp.v4() ? 1 : 2;
            back->send(Msg::Punch, a.encode(), true);
        });
        return;
    }
    if (p.seen > 2) return x->error(Err::Malformed);
    const Session *s = session(c);
    if (!s || !s->relayForUs) return x->error(Err::Denied);
    const Endpoint to = Endpoint::fromWire(p.ep4);
    if (limited("t", 30) || (to.isValid() && limited("h" + groupKey(to, Group::Host), 3))) return x->error(Err::Busy, 60);
    PunchMsg a;
    a.peerId = p.peerId;
    a.nat = quint32(nat());
    const bool hopeless = nat() == NatSymmetric && p.nat == NatSymmetric;
    const bool go = !hopeless && acceptable(to, named());
    if (go) {
        const Endpoint own = ownEndpoint();
        a.ep4 = own.isValid() ? own.wire() : s->hello.observed.size() == 6 ? s->hello.observed : QByteArray();
    }
    x->send(Msg::Punch, a.encode(), true);
    if (go) m_introduced.insert(p.peerId, {c->peerId(), now()});   // [maps-1]
    if (go) probeBurst(p.peerId, to, p.nonce, p.seen == 1 ? 25 : 3);
}

void Node::probeBurst(const QByteArray &peer, const Endpoint &to, quint64 nonce, int left)
{
    if (left <= 0 || m_down) return;
    m_quic->sendProbe(peer, to, nonce);
    m_sentTo.insert(groupKey(to, Group::Host), now());
    QTimer::singleShot(100 + int(QRandomGenerator::global()->bounded(200)), Qt::CoarseTimer, this,   // [timers-615] per punch
                       [this, peer, to, nonce, left] { probeBurst(peer, to, nonce, left - 1); });
}

// ---------------------------------------------------------------- limits
void Node::ban(const QByteArray &peer, qint64 seconds)
{
    m_bans.insert(peer, qMax(m_bans.value(peer, 0), now() + seconds * 1000));
    const auto conns = m_sessions.keys();
    for (QuicConn *c : conns)
        if (c->peerId() == peer) c->close(CloseDenied);
}

bool Node::banned(const QByteArray &peer) const { return m_bans.value(peer, 0) > now(); }

bool Node::mayDial(const Endpoint &e, const QByteArray &root) const
{
    if (named() && isPrivate(e)) return true;
    const auto count = [&](const QByteArray &key) {
        int n = 0;
        const QList<qint64> times = m_failedDials.value(key);
        for (qint64 t : times) n += now() - t < kHour;
        return n;
    };
    if (count(groupKey(e, Group::Host)) >= 8) return false;
    return root.isEmpty() || (count(root + 'h' + groupKey(e, Group::Host)) < 2 && count(root + 's' + groupKey(e, Group::Site)) < 4
                              && count(root + 'b' + groupKey(e, Group::Block)) < 8);
}

void Node::dialFailed(const Endpoint &e, const QByteArray &root)
{
    if (root.isEmpty()) {
        m_failedDials[groupKey(e, Group::Host)] << now();
        return;
    }
    m_failedDials[root + 'h' + groupKey(e, Group::Host)] << now();
    m_failedDials[root + 's' + groupKey(e, Group::Site)] << now();
    m_failedDials[root + 'b' + groupKey(e, Group::Block)] << now();
}

void Node::sweep()
{
    const qint64 t = now();
    const auto prune = [](QHash<QByteArray, QList<qint64>> *h, qint64 ms) {
        for (auto it = h->begin(); it != h->end();) it = recent(&it.value(), now(), ms) ? std::next(it) : h->erase(it);
    };
    static const auto old = [](QHash<QByteArray, qint64> *h, qint64 before) {
        for (auto it = h->begin(); it != h->end();) it = it.value() < before ? h->erase(it) : std::next(it);
    };
    m_rate.prune(t);
    prune(&m_failedDials, kHour);
    old(&m_sentTo, t - kHour);
    old(&m_unasked, t - kHour);
    old(&m_probed, t - kHour);
    old(&m_unreachable, t);
    old(&m_relayBusy, t);
    old(&m_bans, t);
    m_introduced.removeIf([t](const auto &it) { return t - it.value().second >= kMin; });
    const auto conns = m_sessions.keys();
    for (QuicConn *c : conns) {
        const auto s = m_sessions.constFind(c);
        if (s == m_sessions.constEnd() || !s->helloDone || c->streamCount() > 0 || s->relayForUs || s->leafOfOurs) continue;
        // QUIC here keeps a connection alive by itself, so an unused one is closed, not left to time out
        const bool second = connectionTo(c->peerId()) != c;
        // [ed3k-614d] an index node keeps an unused connection 300 s (spec 11 "Keepalive"), as its clients' kept links
        if (t - s->lastUse > (second ? 5000 : m_opt.indexNode ? 300000 : 30000)) c->close(CloseNormal);
    }
    // a router no longer reachable from outside drops ROUTER and RELAY on new connections (Hello), keeps no
    // records any more and takes relays itself; its own Peer changed (10.4 "Own address changed")
    const bool router = actsAsRouter();
    if (router != m_wasRouter) {
        m_wasRouter = router;
        emit logLine(router ? QStringLiteral("ed3k: reachable from outside, acting as a router")
                            : QStringLiteral("ed3k: not reachable from outside, no longer a router"));
        emit addressChanged();                               // its Peer record again, either way (10.4)
    }
    if (nat() != NatOpen) wantRelays();
    if (!named() && t > m_nextTest) askReachTest();
}

// ---------------------------------------------------------------- reaching a peer
void Node::reach(const PeerAddr &p, const Connected &cb, int timeoutMs, bool outbound)
{
    QuicConn *c = connectionTo(p.id, outbound);
    if (c || m_down || !p.usable() || p.id == id() || banned(p.id)) {
        touch(c);
        QTimer::singleShot(0, this, [cb, c = QPointer<QuicConn>(c)] { cb(c); });
        return;
    }
    // an outbound dial is one of its own beside the connection the peer opened (10.2: regardless of 4.6's one
    // connection; the duplicate is closed once verified)
    const QByteArray key = outbound ? p.id + 'o' : p.id;
    auto *d = qobject_cast<PeerDial *>(m_dials.value(key).data());
    if (!d) {
        d = new PeerDial(this, p, outbound);
        m_dials.insert(key, d);
    }
    d->wait(cb, timeoutMs);
}

int Node::handshakesForTests() const
{
    int n = 0;
    for (const Session &s : m_sessions) n += s.conn && !s.conn->isReady();
    return n;
}

QList<quint64> Node::punchNoncesForTests(const QByteArray &id) const
{
    const auto *d = qobject_cast<const PeerDial *>(m_dials.value(id).data());
    return d ? d->nonces() : QList<quint64>();
}

void PeerDial::wait(const Node::Connected &cb, int timeoutMs)
{
    const quint64 token = ++m_lastWaiter;
    m_waiting.insert(token, cb);
    QTimer::singleShot(timeoutMs, this, [this, token] {
        const Node::Connected f = m_waiting.take(token);
        if (m_done || !f) return;
        const QPointer<PeerDial> self(this);
        f(nullptr);                                            // a dial punching goes on for its tries
        if (self && !m_done && m_waiting.isEmpty() && !m_punching) finish(nullptr);
    });
}

PeerDial::PeerDial(Node *n, const PeerAddr &p, bool outbound)
    : QObject(n), m_node(n), m_peer(p), m_outbound(outbound)
{
    connect(n, &Node::sessionReady, this, [this](QuicConn *c) {
        if (c->peerId() == m_peer.id && (!m_outbound || c->weDialled())) finish(c);
    });
    connect(n, &Node::probeSeen, this, [this](quint64 nonce, const Endpoint &from) {
        // 9.5 step 4: the nonce of the punch running, before its answer or <= 5 s after; at most 1 distinct PROBE
        // source dialled per family and punch
        if (!m_nonce || nonce != m_nonce || !acceptable(from, m_node->named()) || m_probeFamilies.contains(from.v4())
            || (m_answerAt && Node::now() - m_answerAt > 5 * Node::second()))
            return;
        m_probeFamilies.insert(from.v4());
        ++m_node->m_probeDials;
        dial(from, 8000, m_asked);
    });
    connect(&m_punchTimer, &QTimer::timeout, this, &PeerDial::punch);
    m_punchTimer.setSingleShot(true);
    QTimer::singleShot(kLife, this, [this] { finish(nullptr); });
    const bool canPunch = !p.relays.isEmpty() && n->m_unreachable.value(p.id, 0) <= Node::now();
    if (p.ep.isValid()) dial(p.ep, 10000);
    m_punching = canPunch;
    if (canPunch) m_punchTimer.start(p.ep.isValid() && m_open ? 2000 : 0);
    else if (!m_open) QTimer::singleShot(0, this, &PeerDial::checkOver);
}

void PeerDial::dial(const Endpoint &to, int timeoutMs, const QByteArray &helper)
{
    if (m_done || m_dialled.contains(to.wire()) || !m_node->mayDial(to, {})) return;
    ++m_open;
    QuicConn *c = m_node->m_quic->dial(m_peer.id, to, timeoutMs);
    m_dialled.insert(to.wire(), c);
    m_node->addConn(c);
    if (const auto s = m_node->m_sessions.find(c); s != m_node->m_sessions.end()) s->helper = helper;   // [maps-1]
    connect(c, &QuicConn::closed, this, [this, c, to] {
        if (c->peerId().isEmpty()) m_node->dialFailed(to, {});
        m_dialled.remove(to.wire());
        --m_open;
        checkOver();
    });
}

// 9.5 step 4: one handshake per address; a dial to the answer's address already running starts again when the
// answer arrives, only while no packet came from T on it, so its Initials fall into T's 5 s of PROBEs and a
// progressing handshake is never killed (fourth fix round, 10)
void PeerDial::dialAnswer(const Endpoint &to, int timeoutMs)
{
    const auto it = m_dialled.constFind(to.wire());
    if (it != m_dialled.constEnd()) {
        const QPointer<QuicConn> c = it.value();
        if (m_done || (c && (c->bytesIn() > 0 || c->isReady())) || !m_node->mayDial(to, {})) return;
        m_dialled.remove(to.wire());
        if (c) {
            QObject::disconnect(c, &QuicConn::closed, this, nullptr);
            --m_open;
            c->close(CloseNormal);
        }
        ++m_node->m_redials;
    }
    dial(to, timeoutMs, m_asked);
}

void PeerDial::punch()
{
    if (m_done || m_asking || m_peer.relays.isEmpty()) return;
    const int n = int(m_peer.relays.size());
    if (m_inTry == 0) {                                        // a new try
        ++m_tries;
        m_allDeclined = true;
    }
    if (m_inTry >= n) return nextRelay(false);
    const Contact r = m_peer.relays[m_relay++ % n];
    ++m_inTry;
    if (m_node->m_relayBusy.value(r.id + m_peer.id, 0) > Node::now()) return nextRelay(false);   // BUSY for (R, T)
    m_asking = true;
    m_asked = r.id;
    m_nonce = QRandomGenerator::global()->generate64() | 1;    // a new nonce for each relay asked: a new punch
    m_nonceList << m_nonce;
    m_answerAt = 0;
    m_probeFamilies.clear();
    PeerAddr relay;
    relay.id = r.id;
    relay.ep = r.ep;
    const QPointer<PeerDial> self(this);
    m_node->reach(relay, [self, rid = r.id](QuicConn *c) {
        if (!self || self->m_done) return;
        if (!c) return self->nextRelay(false);
        PunchMsg p;
        p.peerId = self->m_peer.id;
        p.nat = quint32(self->m_node->nat());
        p.nonce = self->m_nonce;
        const Endpoint own = self->m_node->ownEndpoint();
        p.ep4 = own.isValid() ? own.wire() : self->m_node->session(c) ? self->m_node->session(c)->hello.observed : QByteArray();
        self->m_node->request(c, Msg::Punch, p.encode(), 7000, [self, rid](int type, const QByteArray &body) {
            if (!self || self->m_done) return;
            PunchMsg a;
            if (type == int(Msg::Error)) {
                ErrorMsg e;
                if (e.parse(body) && e.code == Err::Busy)
                    // [ed3k-avail] the authors' finding 4 (5.6): no retry_after is 60 s, more than 24 h is 24 h
                    self->m_node->m_relayBusy.insert(rid + self->m_peer.id,
                                                     Node::now() + qint64(e.retryAfter ? qMin<quint32>(e.retryAfter, 24 * 3600) : 60) * Node::second());
                return self->nextRelay(false);
            }
            if (type != int(Msg::Punch) || !a.parse(body) || a.peerId != self->m_peer.id) return self->nextRelay(false);
            const Endpoint to = Endpoint::fromWire(a.ep4);
            if (!acceptable(to, self->m_node->named())) return self->nextRelay(true);   // declined through this relay
            self->m_answerAt = Node::now();
            self->dialAnswer(to, 8000);                            // its probes open the way for these packets
            // a way through this relay: the try ends with it; failed when no handshake came 8 s after the answer
            self->m_allDeclined = false;
            self->m_inTry = int(self->m_peer.relays.size());
            QTimer::singleShot(int(8 * Node::second()), self, [self] {
                if (!self || self->m_done) return;
                self->m_asking = false;
                self->nextRelay(false);
            });
        });
    }, 6000);
}

void PeerDial::nextRelay(bool declined)
{
    if (m_done) return;
    m_asking = false;
    if (!declined) m_allDeclined = false;                     // failed, BUSY or skipped: no decline
    if (m_inTry < int(m_peer.relays.size())) return punch();   // T's next listed relay in the same try
    // the try is over: every relay declined -> unreachable at once; else up to 3 tries, the next one starting with a
    // relay the last did not ask (m_relay goes on from there)
    m_inTry = 0;
    if (!m_allDeclined && m_tries < 3) {
        m_punchTimer.start(int(Node::second()));
        return;
    }
    m_node->m_unreachable.insert(m_peer.id, Node::now() + 30 * kMin);
    m_punching = false;
    if (m_waiting.isEmpty()) return finish(nullptr);           // its callers gave up already
    checkOver();
}

void PeerDial::checkOver()
{
    if (!m_done && m_open == 0 && !m_asking && !m_punchTimer.isActive()) finish(nullptr);
}

void PeerDial::finish(QuicConn *c)
{
    if (m_done) return;
    m_done = true;
    m_node->m_dials.remove(m_outbound ? m_peer.id + 'o' : m_peer.id);
    deleteLater();
    // third audit, transport 1 (4.6): one handshake completed, the others of this dial still running are closed, so
    // they do not finish, send Hello and count in T's budget
    if (c)
        for (const QPointer<QuicConn> &d : std::as_const(m_dialled))
            if (d && d != c && !d->isReady()) {
                QObject::disconnect(d, &QuicConn::closed, this, nullptr);
                d->close(CloseNormal);
            }
    const QPointer<QuicConn> conn(c);
    for (const auto &cb : std::exchange(m_waiting, {})) cb(conn);
}

} // namespace mx::ed3k

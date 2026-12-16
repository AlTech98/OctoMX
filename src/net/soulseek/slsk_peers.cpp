// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: connections to and from other users. A connection is tried directly and, through the
// server, from the other side at the same time; what works first is used. Messages of others are
// limited in length by their kind; a list nobody asked for closes the connection.
#include "slsk_plugin_impl.h"
#include "slsk_source.h"
#include "slsk_upload.h"

#include "mx/settings_keys.h"
#include "mx/ui_text.h"

#include <QtCore/QRandomGenerator>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

namespace mx::slsk {

namespace {
// What each number has to allow an honest user is in docs/status/slsk-1.md, "Limits": change both.
// Every kind of connection has its own share, so none can use up the others': those that come in, those
// others ask us to make (strangers, and the users we exchange files with), our own. A full share, host or
// user gives up an idle connection for the next one (spare): most programs stay connected after one answer.
constexpr int kMaxIncoming = 150, kMaxPierced = 100, kMaxWantedPierced = 80;
constexpr int kPerHost = 5;              // connections from one address, or made for one user or to one address
constexpr int kWantedPerHost = 10;       // made to one address for users we exchange files with
constexpr int kPerLanHost = 60;          // a router can stand for everybody
constexpr int kMaxWaits = 150;
constexpr int kMaxPiercing = 60, kMaxWantedPiercing = 50;   // of them not connected yet
constexpr int kPierceMs = 5000, kWantedPierceMs = 10000;    // and how long that may take
constexpr int kPierceQueuePerUser = 3, kWantedFilesPerUser = 10;
constexpr int kMaxPierceQueue = 1000;
constexpr qint64 kPierceMaxAgeMs = 15000;
constexpr int kMaxChecks = 100;
constexpr int kMaxHeld = 1000;
constexpr qint64 kMaxHeldBytes = 256 * 1024;
constexpr qint64 kUnread = 512 * 1024;   // somebody asks and does not read the answers
constexpr qint64 kMaxUnsent = 64 << 20;  // lists on their way, all together
quint32 randomToken() { return QRandomGenerator::system()->generate(); }
}

// ---------------------------------------------------------------- links
qint64 SoulseekPlugin::unsentBytes() const
{
    qint64 n = 0;
    for (const PeerLink *l : m_links) n += l->pendingBytes();
    return n;
}

void SoulseekPlugin::addLink(PeerLink *l)
{
    m_links << l;
    connect(l, &PeerLink::traffic, this, [this, l](bool up, qint64 n) { account(up, n, l->type() == 'F'); });
    connect(l, &PeerLink::closed, this, [this, l](const QString &) {
        m_links.removeAll(l);
        m_held.remove(l);
        if (m_peers.value(l->user()) == l) {
            m_peers.remove(l->user());
            // often there were two, made at the same time from both sides: the other one is still his
            for (PeerLink *o : std::as_const(m_links))
                if (o->trusted && o->type() == 'P' && o->user() == l->user() && o->isReady()) m_peers.insert(o->user(), o);
        }
        m_candidates.remove(l);
        if (m_parent == l) {
            m_parent = nullptr;
            if (m_login == LoggedIn && m_wantSearches) dropParent(true);
        }
    });
}

bool SoulseekPlugin::lanIp(quint32 ip) const
{
    return (ip >> 24) == 10 || (ip >> 16) == 0xC0A8 || (ip >> 20) == 0xAC1 || (ip >> 16) == 0xA9FE || (testLan && (ip >> 8) == testLan);
}

bool SoulseekPlugin::working(PeerLink *l) const
{
    if (l->isClosed() || l->pendingBytes() > 0 || l->listWaits || m_held.contains(l) || m_whois.contains(l->user())) return true;
    for (const Browse &b : m_browses) if (b.user.id == l->user()) return true;
    return false;
}

// May it end to make room for another one? Nobody waits for anything on it.
bool SoulseekPlugin::spare(PeerLink *l) const
{
    return !working(l) && (l->answered || l->quietMs() >= (l->type() == 'F' ? 5000 : 1000));
}

// A user a file goes to or comes from now keeps two connections, his main one first. Who only queued a file is
// anybody: one file is quickly asked for, from as many accounts and addresses as somebody likes.
QSet<PeerLink *> SoulseekPlugin::kept(const QList<PeerLink *> &of) const
{
    QHash<QString, int> n;
    QSet<PeerLink *> k;
    for (int main = 1; main >= 0; --main)
        for (PeerLink *l : of) {
            if (!l->trusted || (m_peers.value(l->user()) == l) != bool(main) || n.value(l->user()) >= 2) continue;
            bool busy = m_uploads->busyWith(l->user());
            for (SlskSource *s : m_sources) if (s->user() == l->user()) busy = true;   // we chose him
            if (!busy) continue;
            ++n[l->user()];
            k.insert(l);
        }
    return k;
}

// All places are taken: who gives one to a host that has `mine` of them? A connection that is spare, first one
// of which we do not know whose it is. Else the host with the most, when it has more than that host gets: many
// connections of few hosts are nothing an honest user needs. With `anyone`, last: the oldest one, where nothing
// waits if there is such a one, when it is not quite new (every place has a host of its own: more than an honest
// user's day brings). Never what a user with a transfer running keeps.
PeerLink *SoulseekPlugin::leaver(const QList<PeerLink *> &of, int mine, const std::function<quint32(PeerLink *)> &host, bool anyone) const
{
    PeerLink *best = nullptr;
    for (PeerLink *l : of)
        if (spare(l) && (!best || (l->trusted != best->trusted ? !l->trusted : l->quietMs() > best->quietMs()))) best = l;
    if (best) return best;
    const QSet<PeerLink *> keep = kept(of);
    QHash<quint32, int> hosts;
    for (PeerLink *l : of) ++hosts[host(l)];
    int most = mine + 1;
    for (PeerLink *l : of) {
        const int n = hosts.value(host(l));
        if (n < most || (n == most && best && l->quietMs() <= best->quietMs()) || keep.contains(l)) continue;
        most = n;
        best = l;
    }
    if (best || !anyone) return best;
    bool idle = false;   // (one who does not read what we send him is not protected by that)
    for (PeerLink *l : of) {
        if (keep.contains(l) || l->ageMs() < 2000) continue;
        const bool i = !working(l);
        if (!best || i > idle || (i == idle && l->ageMs() > best->ageMs())) { best = l; idle = i; }
    }
    return best;
}

// One host has a few connections only, all together have their number. One that has nothing to do makes room for
// the next (many users can be behind one address, each brings one answer to a search).
bool SoulseekPlugin::roomFor(quint32 ip)
{
    if (m_hosts.value(ip).liarUntil > m_clock.elapsed()) return false;
    QList<PeerLink *> all, his;
    for (PeerLink *l : std::as_const(m_links)) {
        if (l->isOut() || l->isClosed()) continue;
        all << l;
        if (l->peerIp() == ip) his << l;
    }
    const auto host = [](PeerLink *l) { return l->peerIp(); };
    PeerLink *end = nullptr;
    if (his.size() >= (lanIp(ip) ? kPerLanHost : kPerHost)) end = leaver(his, int(his.size()), host);
    else if (all.size() < kMaxIncoming) return true;
    else end = leaver(all, int(his.size()) + 1, host, true);
    if (!end) return false;
    end->close();
    return all.size() - 1 < kMaxIncoming;
}

// One list at a time for a user, however many connections he has, and a limit for all together: a list
// nobody reads stays in our memory.
bool SoulseekPlugin::listFits(const PeerLink *to, qint64 size) const
{
    qint64 all = size;
    for (const PeerLink *l : m_links) {
        const qint64 n = l->pendingBytes();
        all += n;
        if (n > kUnread && l->user() == to->user()) return false;
    }
    return all <= kMaxUnsent;
}

void SoulseekPlugin::onIncoming(QTcpServer *srvr, bool obfuscated)
{
    while (QTcpSocket *s = srvr->nextPendingConnection()) {
        if (m_login != LoggedIn || !roomFor(s->peerAddress().toIPv4Address())) {
            s->abort();
            s->deleteLater();
            continue;
        }
        auto *l = new PeerLink(s, false, obfuscated, this);
        addLink(l);
        connect(l, &PeerLink::initReceived, this, [this, l](const QString &user, char type) {
            m_lastIncoming = m_clock.elapsed();
            ++m_incomingCount;
            // we take no children; and nobody else is us
            if (type == 'D' || user == m_user || isIgnored(user)) return l->close();
            linkReady(l);
        });
        connect(l, &PeerLink::pierceReceived, this, [this, l](quint32 token) {
            m_lastIncoming = m_clock.elapsed();
            ++m_incomingCount;
            // the token is random and went to this user through the server; the address has to fit too
            Wait *w = m_waits.value(token);
            if (!w) return l->close();   // too late, or never asked for
            l->adopt(w->user, w->type);
            if (w->type == 'P') linkReady(l);   // what it sends meanwhile is held
            verify(l, [this, l, token](bool yes) {
                Wait *x = m_waits.value(token);
                if (!yes || !x || l->isClosed()) return l->close();   // the wait goes on for the real one
                finishWait(x, l, QString());
            }, true);
        });
        l->expectInit();
        if (s->bytesAvailable() > 0) QMetaObject::invokeMethod(s, "readyRead", Qt::QueuedConnection);
    }
}

PeerLink *SoulseekPlugin::existingPeer(const QString &user) const
{
    const QPointer<PeerLink> l = m_peers.value(user);
    return l && l->isReady() ? l.data() : nullptr;
}

qint64 SoulseekPlugin::messageLimit(PeerLink *l, quint32 code) const
{
    switch (code) {
    case peer::SharesResponse:   // asked for on this very connection, or the connection ends here
        if (l->trusted) for (const Browse &b : m_browses) if (b.user.id == l->user()) return qint64(96) << 20;
        return 0;
    case peer::SearchResponse: return 512 * 1024;
    case peer::UserInfoResponse: return l->trusted && m_whois.contains(l->user()) ? 8 << 20 : 0;
    case peer::FolderResponse: return 0;   // never asked for
    default: return 64 * 1024;
    }
}

void SoulseekPlugin::wireMessages(PeerLink *l)
{
    if (l->wired) return;
    l->wired = true;
    l->setLimit([this, l](quint32 c) { return messageLimit(l, c); });
    connect(l, &PeerLink::message, this, [this, l](quint32 code, const QByteArray &d) { onPeerMessage(l, code, d); });
}

void SoulseekPlugin::linkReady(PeerLink *l)
{
    if (l->type() == 'F') return onFileLink(l);
    if (l->type() != 'P') return;
    // one 'P' connection per user, and only one that is really the user's: the newest is used, the older
    // one ends when it has nothing to send
    if (l->trusted) m_peers.insert(l->user(), l);
    wireMessages(l);
}

// ---------------------------------------------------------------- who is it?
// The address the server has for a user is the proof of a name. Two users behind one router see each
// other's local address: that counts only when the server places the user at our own public address, and not
// when the router shows a local address for everybody.
bool SoulseekPlugin::sameAddress(quint32 peerIp, quint32 serverSays) const
{
    if (peerIp == 0 || serverSays == 0) return false;
    return peerIp == serverSays || (!m_hidden && lanIp(peerIp) && serverSays == m_ownIp);
}

bool SoulseekPlugin::isPartner(const QString &user) const
{
    for (SlskSource *s : m_sources) if (s->user() == user) return true;
    return m_uploads->knows(user);
}

void SoulseekPlugin::verify(PeerLink *l, const Then &then, bool hasToken)
{
    if (l->trusted) return then(true);
    const qint64 now = m_clock.elapsed();
    const Address a = m_addr.value(l->user());
    if (a.ip && now - a.at < (a.failed ? 60000 : timing.addressMs) && sameAddress(l->peerIp(), a.ip)) {
        l->trusted = true;
        if (l->type() == 'P' && l->isReady()) m_peers.insert(l->user(), l);
        return then(true);
    }
    // not known, or it moved: the server knows. Strangers share what we ask it, and one address has a small
    // part of that only, also when it hangs up at once; the users we exchange files with are outside the
    // shared part. (a local address can be a router that stands for everybody: no part of its own; who brings
    // our random token was asked by us)
    if (!hasToken && !lanIp(l->peerIp())) {
        if (m_hosts.size() > 10000) m_hosts.clear();
        Host &h = m_hosts[l->peerIp()];
        if (h.seen == 0) { h.ask.burst = 10; h.ask.everyMs = 3000; }
        h.seen = now;
        if (!h.ask.take(now)) return then(false);
    }
    const bool asked = m_checks.contains(l->user());
    if (!isPartner(l->user()) && (m_checks.size() >= kMaxChecks || (!asked && !checkPace.take(now)))) return then(false);
    if (m_checks.size() >= 2 * kMaxChecks) return then(false);
    m_checks.insert(l->user(), Check{l, then, now, l->peerIp()});
    if (!asked) sendServer(srv::GetPeerAddress, Writer().str(l->user()).d);
}

void SoulseekPlugin::answerChecks(const QString &user, quint32 serverSays)
{
    const QList<Check> all = m_checks.values(user);
    m_checks.remove(user);
    for (const Check &c : all) {
        const bool yes = sameAddress(c.ip, serverSays);
        if (!yes) refuted(c.ip, user, serverSays);   // also when the connection is gone
        if (!c.link || c.link->isClosed()) continue;
        if (yes) {
            c.link->trusted = true;
            if (c.link->type() == 'P' && c.link->isReady()) m_peers.insert(user, c.link);
        }
        c.then(yes);
    }
}

// The server sees that user elsewhere. An address of the internet is refused for a minute. A local one is
// not: a router or a container can show its own address for everybody who connects. When it did for a few
// users, nobody can prove that way who he is, and we go on as a program that cannot be reached: the others
// ask through the server, and we connect to them.
void SoulseekPlugin::refuted(quint32 ip, const QString &user, quint32 serverSays)
{
    qCDebug(lcSlsk) << "a connection that claimed another user's name was refused";
    if (!lanIp(ip)) {
        Host &h = m_hosts[ip];
        h.seen = m_clock.elapsed();
        h.liarUntil = h.seen + 60000;
        return;
    }
    if (m_hidden || serverSays == 0 || m_lanRefused.size() > 100) return;
    m_lanRefused.insert(user);
    if (m_lanRefused.size() < 3) return;
    m_hidden = true;
    log(QStringLiteral("a router or container hides who connects to us: connections are made from our side now"));
    sendPorts();
    emitStatus();
}

void SoulseekPlugin::hold(PeerLink *l, quint32 code, const QByteArray &d)
{
    const bool first = !m_held.contains(l);
    Held &h = m_held[l];
    // somebody asks for a whole collection at once: more than he would get a place for
    if (code == peer::QueueUpload && (h.messages.size() >= kMaxHeld - 100 || h.bytes > kMaxHeldBytes / 2)) return;
    h.messages << qMakePair(code, d);
    h.bytes += d.size() + 16;
    if (h.messages.size() > kMaxHeld || h.bytes > kMaxHeldBytes) return l->drop();
    if (!first || l->trusted) return;
    const QPointer<PeerLink> pl(l);
    verify(l, [this, pl](bool yes) {
        if (!pl) return;
        if (yes) releaseHeld(pl);
        else pl->drop();
    });
}

void SoulseekPlugin::releaseHeld(PeerLink *l)
{
    if (!l->trusted || !m_sharesReady) return;
    const Held h = m_held.take(l);
    const QPointer<PeerLink> pl(l);
    for (const auto &m : h.messages) {
        if (!pl || pl->isClosed()) return;
        handleMessage(l, m.first, m.second);
    }
}

void SoulseekPlugin::reply(PeerLink *l, quint32 code, const QByteArray &body)
{
    if (l->pendingBytes() < kUnread) l->send(code, body);
}

// ---------------------------------------------------------------- asking for a connection
void SoulseekPlugin::withPeer(const QString &user, char type, QObject *ctx, const LinkCallback &cb)
{
    const QPointer<QObject> who(ctx);
    auto no = [this, who, cb](const QString &why) {
        QTimer::singleShot(0, this, [who, cb, why] { if (who) cb(nullptr, why); });
    };
    if (m_login != LoggedIn) return no(MX_TR("not logged in to Soulseek"));
    if (user.isEmpty() || user == m_user) return no(MX_TR("that is you"));
    if (type == 'P') {
        if (PeerLink *l = existingPeer(user)) {
            l->touch();
            l->brief = false;   // in use now
            const QPointer<PeerLink> pl(l);
            QTimer::singleShot(0, this, [this, who, cb, pl, user, type] {
                if (!who) return;
                if (pl && pl->isReady()) cb(pl, QString());
                else withPeer(user, type, who, cb);   // it ended meanwhile
            });
            return;
        }
        for (Wait *w : std::as_const(m_waits))
            if (w->user == user && w->type == 'P') { w->who << qMakePair(who, cb); return; }
    }
    if (m_waits.size() >= kMaxWaits) return no(MX_TR("too many connections are being made"));
    auto *w = new Wait;
    w->user = user;
    w->type = type;
    w->at = m_clock.elapsed();
    do { w->token = randomToken(); } while (w->token == 0 || m_waits.contains(w->token));
    w->who << qMakePair(who, cb);
    m_waits.insert(w->token, w);
    // the other side can only connect to us when we listen
    if (m_port && !m_hidden) sendServer(srv::ConnectToPeer, Writer().u32(w->token).str(user).str(QString(QLatin1Char(type))).d);
    else w->indirectFailed = true;
    const Address a = m_addr.value(user);
    if (a.ip && !a.failed && m_clock.elapsed() - a.at < timing.addressMs) dialDirect(w, a, a.obfPort != 0);
    else sendServer(srv::GetPeerAddress, Writer().str(user).d);
}

void SoulseekPlugin::onAddress(const QByteArray &d)
{
    Reader r(d);
    const QString user = r.str(256);
    Address a;
    a.ip = r.u32();
    const quint32 port = r.u32();
    if (!r.ok()) return;
    a.port = port > 65535 ? 0 : quint16(port);
    const quint32 obf = r.left() >= 4 ? r.u32() : 0;
    const quint16 obfPort = r.left() >= 2 ? r.u16() : 0;
    if (obf == 1 && r.ok()) a.obfPort = obfPort;
    a.at = m_clock.elapsed();
    if (a.ip) {
        if (m_addr.size() > 5000) m_addr.clear();
        m_addr.insert(user, a);
    } else {
        m_addr.remove(user);   // offline
    }
    answerChecks(user, a.ip);
    const auto waits = m_waits.values();
    for (Wait *w : waits) {
        if (m_waits.key(w, 0) == 0 || w->user != user || w->dialled) continue;
        if (a.ip == 0) finishWait(w, nullptr, MX_TR("the user is offline"));
        else dialDirect(w, a, a.obfPort != 0);
    }
}

void SoulseekPlugin::dialDirect(Wait *w, const Address &a, bool obfuscated)
{
    w->dialled = true;
    // file connections carry plain data, only their first message could be obfuscated: use the plain port
    if (w->type != 'P' || !m_ctx.settings || !m_ctx.settings->b(keys::soulseek::Obfuscation)) obfuscated = false;
    if (!obfuscated) w->triedPlain = true;
    const quint16 port = obfuscated ? a.obfPort : a.port;
    QTcpSocket *s = port ? newSocket(nullptr) : nullptr;
    if (!s) {
        w->directFailed = true;
        return checkWait(w);
    }
    ++m_dialled;
    auto *l = new PeerLink(s, true, obfuscated, this);
    l->trusted = true;
    l->sendInitOnConnect(frame8(1, Writer().str(m_user).str(QString(QLatin1Char(w->type))).u32(0).d), w->user, w->type);
    addLink(l);
    w->direct = l;
    const quint32 token = w->token;
    connect(l, &PeerLink::ready, this, [this, l, token] {
        ++m_dialledOk;
        Wait *x = m_waits.value(token);
        if (!x) return l->close();   // the other way was faster
        finishWait(x, l, QString());
    });
    connect(l, &PeerLink::closed, this, [this, l, token, a] {
        Wait *x = m_waits.value(token);
        if (!x || x->direct != l) return;
        x->direct = nullptr;
        if (!x->triedPlain) return dialDirect(x, a, false);
        x->directFailed = true;
        // asked again next time, the user may have moved; for a while the address still tells who he is
        if (m_addr.contains(x->user)) m_addr[x->user].failed = true;
        checkWait(x);
    });
    s->connectToHost(QHostAddress(a.ip), port);
}

void SoulseekPlugin::onPierceFailed(quint32 token)
{
    if (Wait *w = m_waits.value(token)) {
        w->indirectFailed = true;
        checkWait(w);
    }
}

void SoulseekPlugin::checkWait(Wait *w)
{
    if (w->directFailed && w->indirectFailed) finishWait(w, nullptr, MX_TR("the user cannot be reached"));
    else if (m_clock.elapsed() - w->at > timing.peerTimeoutMs) finishWait(w, nullptr, MX_TR("the user did not answer"));
}

void SoulseekPlugin::finishWait(Wait *w, PeerLink *l, const QString &why)
{
    m_waits.remove(w->token);
    const QPointer<PeerLink> link(l), direct = w->direct;
    const auto who = w->who;
    delete w;
    if (direct && direct != l) direct->close();
    if (l && l->type() == 'P') linkReady(l);
    for (const auto &c : who) if (c.first) c.second(link && link->isReady() ? link.data() : nullptr, why);
}

// ---------------------------------------------------------------- somebody wants us to connect
void SoulseekPlugin::onConnectRequest(const QByteArray &d)
{
    Reader r(d);
    Pierce p;
    p.user = r.str(256);
    const QByteArray type = r.bytes(4);
    p.ip = r.u32();
    const quint32 port = r.u32();
    p.token = r.u32();
    if (!r.ok() || type.size() != 1 || p.user.isEmpty()) return;
    p.type = type.at(0);
    p.port = port > 65535 ? 0 : quint16(port);
    p.at = m_clock.elapsed();
    if ((p.type != 'P' && p.type != 'F') || p.ip == 0 || p.port == 0 || isIgnored(p.user) || p.user == m_user) {
        if (m_replyPace.take(p.at)) sendServer(srv::CantConnectToPeer, Writer().u32(p.token).str(p.user).d);
        return;
    }
    // users we download from or upload to come first, the many answers to a search wait
    p.wanted = isPartner(p.user);
    int same = 0;
    for (const Pierce &o : std::as_const(m_pierces)) if (o.user == p.user && o.type == p.type) ++same;
    if (same >= (p.wanted && p.type == 'F' ? kWantedFilesPerUser : kPierceQueuePerUser)) return;
    if (m_pierces.size() >= kMaxPierceQueue) {
        // full of answers to a search: the last of them makes room for a user who brings or wants a file
        qsizetype i = m_pierces.size() - 1;
        while (i >= 0 && m_pierces.at(i).wanted) --i;
        if (!p.wanted || i < 0) return;
        m_pierces.removeAt(i);
    }
    if (p.wanted && p.type == 'F') m_pierces.prepend(p);   // a file first
    else if (p.wanted) {
        qsizetype i = 0;
        while (i < m_pierces.size() && m_pierces.at(i).wanted) ++i;
        m_pierces.insert(i, p);
    } else {
        m_pierces << p;
    }
    pumpSoon();   // several come in one go
}

// Makes the connections others asked for. What counts is how many are there, not only those that are
// being made: a user who lets us connect again and again has his five, then an idle one ends for the next.
// Strangers and the users we exchange files with are counted apart.
void SoulseekPlugin::pumpPierces()
{
    const qint64 now = m_clock.elapsed();
    int open[2] = {0, 0}, connecting[2] = {0, 0};
    QHash<QString, int> byUser;      // user and kind
    QHash<quint32, int> byHost[2];
    const auto kind = [](const QString &user, char type) { return user + QLatin1Char(type); };
    for (PeerLink *l : std::as_const(m_links)) {
        if (!l->pierced || l->isClosed()) continue;
        ++open[l->wanted];
        if (!l->isReady()) ++connecting[l->wanted];
        ++byUser[kind(l->user(), l->type())];
        ++byHost[l->wanted][l->dialIp];
    }
    const auto makeRoom = [&](int mine, const std::function<bool(PeerLink *)> &fits) {
        QList<PeerLink *> of;
        for (PeerLink *l : std::as_const(m_links)) if (l->pierced && l->isReady() && fits(l)) of << l;
        PeerLink *l = leaver(of, mine, [](PeerLink *x) { return x->dialIp; });
        if (!l) return false;
        --open[l->wanted];
        --byUser[kind(l->user(), l->type())];
        --byHost[l->wanted][l->dialIp];
        l->close();
        return true;
    };
    for (qsizetype i = 0; i < m_pierces.size();) {
        const Pierce p = m_pierces.at(i);
        const bool w = p.wanted;
        if (now - p.at > kPierceMaxAgeMs) { m_pierces.removeAt(i); continue; }
        if (connecting[w] >= (w ? kMaxWantedPiercing : kMaxPiercing)) {
            if (!w) return;   // the wanted ones stand in front
            ++i;
            continue;
        }
        const QString who = kind(p.user, p.type);
        // its turn comes when one of them ends
        if (byUser.value(who) >= kPerHost) {
            if (!makeRoom(kPerHost, [&](PeerLink *l) { return kind(l->user(), l->type()) == who; })) ++i;
            continue;
        }
        if (byHost[w].value(p.ip) >= (w ? kWantedPerHost : kPerHost)) {
            if (!makeRoom(kWantedPerHost, [&](PeerLink *l) { return l->wanted == w && l->dialIp == p.ip; })) ++i;
            continue;
        }
        if (open[w] >= (w ? kMaxWantedPierced : kMaxPierced) && !makeRoom(byHost[w].value(p.ip) + 1, [&](PeerLink *l) { return l->wanted == w; })) {
            if (!w) return;
            ++i;
            continue;
        }
        m_pierces.removeAt(i);
        QTcpSocket *s = newSocket(nullptr);
        if (!s) return;
        ++open[w];
        ++connecting[w];
        ++byUser[who];
        ++byHost[w][p.ip];
        ++m_dialled;
        auto *l = new PeerLink(s, true, false, this);
        l->trusted = true;   // the server named this user and this address
        l->pierced = true;
        l->wanted = w;
        l->dialIp = p.ip;
        l->sendInitOnConnect(frame8(0, Writer().u32(p.token).d), p.user, p.type, w ? kWantedPierceMs : kPierceMs);
        addLink(l);
        auto made = std::make_shared<bool>(false);
        connect(l, &PeerLink::ready, this, [this, l, made] {
            *made = true;
            ++m_dialledOk;
            linkReady(l);
            pumpSoon();
        });
        connect(l, &PeerLink::closed, this, [this, made, p] {
            if (!*made && m_replyPace.take(m_clock.elapsed())) sendServer(srv::CantConnectToPeer, Writer().u32(p.token).str(p.user).d);
            pumpSoon();
        });
        s->connectToHost(QHostAddress(p.ip), p.port);
    }
}

// ---------------------------------------------------------------- file connections
// The uploader says which upload it is with a token of 4 bytes; a source that agreed to that upload
// takes the connection.
void SoulseekPlugin::onFileLink(PeerLink *l)
{
    connect(l, &PeerLink::rawData, this, [this, l] {
        if (l->buffered() < 4 || l->listWaits) return;   // the token is not complete yet
        l->listWaits = true;
        const QPointer<PeerLink> pl(l);
        QTimer::singleShot(0, l, [this, pl] {
            if (!pl || pl->isClosed()) return;
            verify(pl, [this, pl](bool yes) {
                if (!pl || pl->isClosed()) return;
                if (!yes) return pl->close();
                const QString user = pl->user();
                QByteArray got;
                QTcpSocket *s = pl->takeSocket(&got);
                if (!s) return;
                for (SlskSource *src : std::as_const(m_sources)) if (src->takeFile(user, got, s)) return;
                s->abort();
                s->deleteLater();
            });
        });
    });
}

// ---------------------------------------------------------------- messages
void SoulseekPlugin::onPeerMessage(PeerLink *l, quint32 code, const QByteArray &d)
{
    // Answers to a search are only shown, under the name they claim: nothing is done for that user, and a
    // download from a result goes to the real one (withPeer). Everything else waits for the proof.
    l->answered = code == peer::SearchResponse;
    if (l->answered) return onSearchResponse(l, d);
    if (!l->trusted || !m_sharesReady || m_held.contains(l)) return hold(l, code, d);
    handleMessage(l, code, d);
}

void SoulseekPlugin::handleMessage(PeerLink *l, quint32 code, const QByteArray &d)
{
    const QString user = l->user();
    Reader r(d);
    switch (code) {
    case peer::SharesRequest: {
        if (!browseAllowed(user)) {
            // an empty list: the protocol has no "no"
            reply(l, peer::SharesResponse, deflateZ(Writer().u32(0).u32(0).u32(0).d));
            break;
        }
        if (l->listWaits || l->pendingBytes() > kUnread) break;   // one list at a time
        if (!m_sharesMessage.isEmpty()) {
            if (listFits(l, m_sharesMessage.size())) l->send(peer::SharesResponse, m_sharesMessage);
            break;
        }
        l->listWaits = true;
        const QPointer<PeerLink> pl(l);
        work([this, pl, idx = m_shares]() -> std::function<void()> {
            const QByteArray z = idx->sharesMessage();
            return [this, pl, idx, z] {
                if (idx == m_shares) m_sharesMessage = z;
                if (!pl) return;
                pl->listWaits = false;
                // [net-611] files left while it was made: the list of now, when it is there
                if (!m_sharesReady) return hold(pl, peer::SharesRequest, QByteArray());
                if (idx != m_shares) return handleMessage(pl, peer::SharesRequest, QByteArray());
                if (listFits(pl, z.size())) pl->send(peer::SharesResponse, z);
            };
        });
        break;
    }
    case peer::SharesResponse: onSharesResponse(user, d); break;
    case peer::FolderRequest: {
        const quint32 token = r.u32();
        const QString folder = r.str(4096);
        if (!r.ok() || !browseAllowed(user) || l->listWaits || l->pendingBytes() > kUnread) break;
        l->listWaits = true;
        const QPointer<PeerLink> pl(l);
        work([this, pl, token, folder, idx = m_shares]() -> std::function<void()> {
            const QByteArray z = idx->folderMessage(token, folder);
            return [this, pl, z] {
                if (!pl) return;
                pl->listWaits = false;
                if (listFits(pl, z.size())) pl->send(peer::FolderResponse, z);
            };
        });
        break;
    }
    case peer::UserInfoRequest:
        reply(l, peer::UserInfoResponse, Writer().str(QStringLiteral("OctoMX ") + QStringLiteral(MX_VERSION_STRING)).u8(0)
                                            .u32(quint32(m_uploads->slotTotal())).u32(quint32(m_uploads->queued()))
                                            .u8(m_uploads->slotFree() ? 1 : 0).d);
        break;
    case peer::UserInfoResponse: onUserInfo(user, d); break;
    case peer::QueueUpload: {
        const QByteArray path = r.bytes(4096);
        if (r.ok()) m_uploads->request(l, path);
        break;
    }
    case peer::PlaceInQueueRequest: {
        const QByteArray path = r.bytes(4096);
        if (!r.ok()) break;
        const int place = m_uploads->place(user, decodeText(path));
        if (place > 0) reply(l, peer::PlaceInQueueResponse, Writer().str(path).u32(quint32(place)).d);
        break;
    }
    case peer::TransferRequest: {
        const quint32 dir = r.u32(), token = r.u32();
        const QByteArray path = r.bytes(4096);
        if (!r.ok()) break;
        if (dir == 0) {   // the older way to ask for an upload: queued like the newer one
            const bool ok = m_uploads->request(l, path, true);
            reply(l, peer::TransferResponse, Writer().u32(token).u8(0)
                                                .str(ok ? QStringLiteral("Queued") : QStringLiteral("File not shared.")).d);
            break;
        }
        const quint64 size = r.u64();
        if (!r.ok()) break;
        const QString p = decodeText(path);
        QString no = QStringLiteral("Cancelled");
        for (SlskSource *s : std::as_const(m_sources)) {
            if (s->user() != user || s->path() != p) continue;
            if (s->offered(token, size, &no)) { no.clear(); break; }
        }
        if (no.isEmpty()) l->send(peer::TransferResponse, Writer().u32(token).u8(1).d);
        else reply(l, peer::TransferResponse, Writer().u32(token).u8(0).str(no).d);
        break;
    }
    case peer::TransferResponse: {
        const quint32 token = r.u32();
        const bool ok = r.u8() != 0;
        const QString why = ok ? QString() : r.str(1024);
        if (r.ok()) m_uploads->answered(user, token, ok, why);
        break;
    }
    case peer::PlaceInQueueResponse:
    case peer::UploadFailed:
    case peer::UploadDenied: {
        const QString p = decodeText(r.bytes(4096));
        const quint32 place = code == peer::PlaceInQueueResponse ? r.u32() : 0;
        const QString why = code == peer::UploadDenied ? r.str(1024) : QString();
        if (!r.ok()) break;
        const auto src = m_sources;
        for (SlskSource *s : src) {
            if (s->user() != user || s->path() != p) continue;
            if (code == peer::PlaceInQueueResponse) s->placeInQueue(place);
            else if (code == peer::UploadFailed) s->uploadFailed();
            else s->denied(why);
        }
        break;
    }
    default: break;
    }
}

} // namespace mx::slsk

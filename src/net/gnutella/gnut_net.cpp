// SPDX-License-Identifier: GPL-3.0-or-later
// Gnutella plugin: ultrapeer connections, bootstrap (GWebCache / UDP host caches), message
// dispatch, QRP upload, vendor messages.
#include "gnut_plugin_impl.h"
#include "gnut_huge.h"

#include "mx/log_text.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QUrl>
#include <QtCore/QUrlQuery>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QHostInfo>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QUdpSocket>

namespace mx::gnut {

static const QByteArray kBEAR("BEAR", 4), kLIME("LIME", 4), kGTKG("GTKG", 4), kNull(4, '\0');

QList<UltrapeerConnection *> GnutellaPlugin::connectedUps() const
{
    QList<UltrapeerConnection *> l;
    for (UltrapeerConnection *c : m_conns)
        if (c->state() == UltrapeerConnection::Connected) l << c;
    return l;
}

void GnutellaPlugin::logAnsweredSummary()
{
    const qint64 secs = m_answeredLogSecs > 0 ? qMax<qint64>(1, nowSecs() - m_answeredLogSecs) : 60;
    if (m_answeredSinceLog > 0)
        log(QStringLiteral("answered %1 quer%2 with %3 result%4 in the last %5 s")
                .arg(m_answeredSinceLog).arg(m_answeredSinceLog == 1 ? "y" : "ies")
                .arg(m_hitsSinceLog).arg(m_hitsSinceLog == 1 ? "" : "s")
                .arg(secs));
    m_answeredSinceLog = m_hitsSinceLog = 0;
    m_answeredLogSecs = nowSecs();
    // [share-gnut] what could not work in the same time, by reason (numbers only)
    const Stats &n = m_stats, &o = m_statsLogged;
    QStringList push;
    const auto part = [](QStringList *l, int count, const char *what) { if (count > 0) *l << QString::number(count) + QLatin1Char(' ') + QLatin1String(what); };
    part(&push, n.pushesReceived - o.pushesReceived, "received");
    part(&push, n.givsSent - o.givsSent, "connected back (GIV sent)");
    part(&push, n.pushConnectFailed - o.pushConnectFailed, "connect-back failed");
    part(&push, n.pushTimedOut - o.pushTimedOut, "connect-back timed out");
    part(&push, n.pushesOverLimit - o.pushesOverLimit, "dropped: 8 connect-backs running");
    part(&push, n.pushesRepeated - o.pushesRepeated, "dropped: repeated");
    part(&push, n.pushesBadAddress - o.pushesBadAddress, "dropped: address not usable");
    part(&push, n.pushesNotOurs - o.pushesNotOurs, "not for us");
    part(&push, n.pushesUnknownIndex - o.pushesUnknownIndex, "for an index we do not list");
    if (!push.isEmpty()) log(QStringLiteral("PUSH in the last %1 s: %2").arg(QString::number(secs), push.join(QStringLiteral(", "))));
    QStringList queries;
    const int both = n.queriesBothFirewalled - o.queriesBothFirewalled;
    if (both > 0)
        queries << QStringLiteral("%1 because both sides are firewalled (%2 of them for a file we share)")
                       .arg(QString::number(both), QString::number(n.queriesBothFirewalledMatched - o.queriesBothFirewalledMatched));
    part(&queries, n.hitsDropped - o.hitsDropped, "results dropped on a congested link");
    if (!queries.isEmpty()) log(QStringLiteral("not answered in the last %1 s: %2").arg(QString::number(secs), queries.join(QStringLiteral(", "))));
    m_statsLogged = m_stats;
}

void GnutellaPlugin::maintain()
{
    if (!m_started) return;
    const qint64 now = nowSecs();
    if (m_answeredLogSecs == 0) m_answeredLogSecs = now;
    else if (now - m_answeredLogSecs >= 60) logAnsweredSummary();
    int connected = 0, connecting = 0;
    QSet<quint64> busy;
    for (UltrapeerConnection *c : m_conns) {
        busy.insert(c->address().key());
        if (c->state() == UltrapeerConnection::Connected) ++connected;
        else ++connecting;
    }
    const int want = maxUltrapeers();
    // too many (e.g. the user lowered the setting): close the youngest non-manual ones
    if (connected > want) {
        // [ver-1] the ages are read once: connectedMs() grows while std::sort compares, which is no
        // ordering at all, and on a busy machine the sort ran past the list (crash in tst_netsettings_p2p)
        QList<QPair<qint64, UltrapeerConnection *>> aged;
        for (UltrapeerConnection *c : connectedUps()) aged << qMakePair(c->connectedMs(), c);
        std::stable_sort(aged.begin(), aged.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        for (const auto &ac : std::as_const(aged)) {
            UltrapeerConnection *c = ac.second;
            if (connected <= want) break;
            if (m_manualConnect.contains(c->address().key())) continue;
            c->close(QStringLiteral("enough ultrapeers"), 200);
            --connected;
        }
    }
    // parallel attempts: up to 4 more than missing while few are connected
    const int missing = want - connected;
    if (missing > 0) {
        const int parallel = qMin(8, missing + (connected == 0 ? 3 : 1));
        if (connecting < parallel) {
            const QList<HostPort> cands = m_hosts.pick(parallel - connecting, busy, now);
            for (const HostPort &h : cands) startConnection(h);
            if (cands.size() < parallel - connecting || m_hosts.usableCount(now) < 30) bootstrap();
        }
    }
    // expire push waiters / queue entries / recent pushes
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_pushWaits.begin(); it != m_pushWaits.end();) {
        if ((!it->src && !it->browse) || it->deadline < nowMs) it = m_pushWaits.erase(it);
        else ++it;
    }
    for (int i = int(m_uploadQueue.size()) - 1; i >= 0; --i)
        if (now - m_uploadQueue[i].lastPoll > 180) m_uploadQueue.removeAt(i);
    for (auto it = m_recentPushes.begin(); it != m_recentPushes.end();) {
        if (now - it.value() > 30) it = m_recentPushes.erase(it);
        else ++it;
    }
    for (auto it = m_udpCbGuids.begin(); it != m_udpCbGuids.end();) {
        if (now - it.value() > 120) it = m_udpCbGuids.erase(it);
        else ++it;
    }
    checkReachability();   // [share-gnut]
    askPushProxies(false);
    emitStatus();
}

// [share-gnut] "Reachable" is evidence that goes old: an incoming connection proved it. Without one for
// timing.reachableEvidenceMs (30 min) up to two ultrapeers are asked for a TCP connect-back, as at the
// start; when none arrives within timing.connectBackWaitMs (90 s, the Connection Test's wait) we count as
// firewalled again (hits say so, PUSH is needed, push proxies are asked for). While firewalled the same
// requests go out every reachableEvidenceMs, and any incoming connection makes us reachable at once.
// Only in the "auto" mode: the user's "open" or "firewalled" is not second-guessed.
void GnutellaPlugin::checkReachability()
{
    if (!m_started || setting(QString(keys::connection::Firewalled), QStringLiteral("auto")).toString() != QLatin1String("auto")) return;
    // [net-612] firewalled, and the connect-backs of this round (the handshake's, or the Connection Test's) did not
    // come: said once (before, the log said only when one came, or when reachability was lost later)
    if (!m_reachable && m_cbAskedAt.isValid() && !m_cbMissSaid && m_cbAskedAt.elapsed() >= timing.connectBackWaitMs) {
        m_cbMissSaid = true;
        int asked = 0;
        for (UltrapeerConnection *c : m_conns) if (c->connectBackSent) ++asked;
        log(QStringLiteral("no TCP connect-back arrived within %1 s (asked %2 ultrapeer%3): firewalled; uploads need PUSH")
                .arg(QString::number(timing.connectBackWaitMs / 1000), QString::number(asked), asked == 1 ? QString() : QStringLiteral("s")));
    }
    if (m_reachCheck.isValid()) {
        if (m_reachCheck.elapsed() < timing.connectBackWaitMs) return;
        m_reachCheck.invalidate();   // no incoming connection since it started (noteReachable ends it)
        noteFirewalledAgain(QStringLiteral("no incoming connection for %1 min and no connect-back within %2 s")
                                .arg(QString::number(timing.reachableEvidenceMs / 60000), QString::number(timing.connectBackWaitMs / 1000)));
        return;
    }
    const QList<UltrapeerConnection *> ups = connectedUps();
    if (ups.isEmpty()) return;
    if (!m_lastReachCheck.isValid()) { m_lastReachCheck.start(); if (!m_reachable) return; }   // the handshake asked already
    const bool due = m_reachable ? !m_evidence.isValid() || m_evidence.elapsed() >= timing.reachableEvidenceMs
                                 : m_lastReachCheck.elapsed() >= timing.reachableEvidenceMs;
    if (!due) return;
    int asked = 0;
    for (UltrapeerConnection *c : ups) {
        if (asked >= 2) break;
        if (c->vendorMessagesKnown() && !c->supportsVendor(kBEAR, 7)) continue;
        askConnectBack(c);
        ++asked;
    }
    m_lastReachCheck.start();
    if (asked && m_reachable) m_reachCheck.start();
    qCDebug(lcGnut).noquote() << "reachability check:" << asked << "connect-back requests" << (m_reachable ? "(reachable, evidence is old)" : "(firewalled)");
}

void GnutellaPlugin::askPushProxies(bool setChanged)
{
    if (!m_started || !firewalled()) return;
    const qint64 now = nowSecs();
    for (UltrapeerConnection *c : connectedUps()) {
        if (c->pushProxyAddr.isValid()) continue;
        if (c->pushProxyAskedAt) {
            const qint64 ago = now - c->pushProxyAskedAt;
            if (setChanged ? ago < 1 : ago * 1000 < timing.proxyRetryMs) continue;
        }
        sendVendor(c, kLIME, 21, 1, QByteArray(), m_guid);
        c->pushProxyRequested = true;
        c->pushProxyAskedAt = now;
        ++m_stats.pushProxyRequests;
        qCDebug(lcGnut).noquote() << "push proxy requested from" << userText(c->id()) << (setChanged ? "(the set of ultrapeers changed)" : "");
    }
}

void GnutellaPlugin::startConnection(const HostPort &h, bool manual)
{
    if (!h.isValid()) return;
    if (h.ip == m_externalIp && h.port == m_port) { m_hosts.markUseless(h); return; }
    HandshakeConfig cfg;
    cfg.userAgent = m_userAgent;
    cfg.listen = selfAddress();
    cfg.browseHost = browseAllowed(HostPort());
    cfg.handshakeTimeoutMs = qMin(connectTimeoutMs(), 10000) + 5000;   // dead hosts are common: fail fast
    cfg.meter = m_ctx.limiter;   // [glue-3] ultrapeer traffic in the bandwidth graph
    cfg.prepare = [this](QTcpSocket *s) { prepareSocket(s); };   // [net-2]
    cfg.counts = m_messageCounts;   // [maps-1]
    // [enc-1] TLS to hosts known to take it (prefer) or to every host (require)
    if (tlsMode() != TlsMode::Off && ensureTls()) {
        cfg.tls = m_tls;
        cfg.tlsPolicy = tlsPolicy(m_hosts.supportsTls(h));
        cfg.advertiseTls = true;
    } else if (tlsMode() == TlsMode::Require) {
        m_hosts.markFailure(h, 600);
        return;                                   // TLS unavailable: no plain links in require mode
    }
    auto *c = new UltrapeerConnection(h, cfg, this);
    m_conns << c;
    if (manual) m_manualConnect.insert(h.key());
    m_hosts.markAttempt(h);
    connect(c, &UltrapeerConnection::handshakeDone, this, [this, c] { onHandshakeDone(c); });
    connect(c, &UltrapeerConnection::handshakeFailed, this,
            [this, c](int code, const QString &reason, const QList<HostPort> &tryHosts, int retry) {
                int added = 0;
                for (const HostPort &t : tryHosts) if (m_hosts.add(t, QStringLiteral("x-try"))) ++added;
                if (code == -1) return;                           // harvest only (successful handshake)
                ++m_stats.handshakesFailed;
                // [enc-1] TLS refused: plain next time (prefer); a plain attempt the host dropped
                // without a word may come from a host that wants TLS (gtk-gnutella retries with TLS too)
                if (code == 0 && reason.startsWith(QLatin1String("TLS handshake failed"))) m_hosts.setTls(c->address(), false);
                else if (code == 0 && !c->tlsTried() && tlsMode() == TlsMode::Prefer && m_tls &&
                         (reason == QLatin1String("closed during handshake") || reason.contains(QLatin1String("reset"), Qt::CaseInsensitive)))
                    m_hosts.setTls(c->address(), true);
                if (code == 0 && reason.contains(QLatin1String("not an ultrapeer"))) m_hosts.markUseless(c->address());
                else if (code == 0 && reason.contains(QLatin1String("not a Gnutella"))) m_hosts.markUseless(c->address());
                else m_hosts.markFailure(c->address(), code == 503 ? qMax(retry, 600) : retry);
                qCDebug(lcGnut).noquote() << "handshake with" << userText(c->id()) << "failed:" << code << userText(reason) << "(+" << added << "hosts)";
            });
    connect(c, &UltrapeerConnection::messageReceived, this, [this, c](const Message &m) { onMessage(c, m); });
    connect(c, &UltrapeerConnection::closed, this, [this, c](const QString &reason) { onConnectionClosed(c, reason); });
    c->start();
    emit serversChanged();
}

void GnutellaPlugin::learnExternalIp(UltrapeerConnection *c)
{
    bool ok = false;
    const quint32 ip = ipFromString(c->remoteIpSeen(), &ok);
    if (!ok || !ip) return;
    // accept a private address only when the ultrapeer itself is on a private network (tests/LAN)
    if (!isRoutableIp(ip) && isRoutableIp(c->address().ip)) return;
    if (m_externalIp != ip) {
        if (m_externalIp && m_reachable) {
            // [share-gnut] the incoming connections proved the old address: check the new one
            m_evidence.invalidate();
            log(QStringLiteral("the external address changed: reachability is checked again"));
        }
        m_externalIp = ip;
        log(QStringLiteral("external address %1 (reported by %2)").arg(userText(ipToString(ip)), userText(c->id())));
    }
}

void GnutellaPlugin::sendVendor(UltrapeerConnection *c, const QByteArray &vendor, quint16 id, quint16 version,
                                const QByteArray &body, const QByteArray &guid)
{
    Message m = Message::make(MsgVendor, buildVendorPayload(vendor, id, version, body), 1,
                              guid.size() == 16 ? guid : QByteArray(16, '\0'));
    c->send(m);
}

void GnutellaPlugin::onHandshakeDone(UltrapeerConnection *c)
{
    ++m_stats.handshakesOk;
    m_hosts.markSuccess(c->address(), c->vendor());
    // [enc-1] what we learned about TLS
    if (c->encrypted() || c->remoteOffersTls()) m_hosts.setTls(c->address(), true);
    else if (c->tlsFellBack()) m_hosts.setTls(c->address(), false);
    learnExternalIp(c);
    QString tlsNote;
    if (c->encrypted()) tlsNote = QStringLiteral(", TLS (%1)").arg(c->tlsInfo());
    else if (c->tlsFellBack()) tlsNote = QStringLiteral(", plain (TLS failed: %1)").arg(c->tlsInfo().left(80));
    else tlsNote = c->remoteOffersTls() ? QStringLiteral(", plain (offers TLS)") : QStringLiteral(", plain");
    log(QStringLiteral("connected to ultrapeer %1 (%2) in %3 ms%4%5").arg(userText(c->id()), userText(c->vendor())).arg(c->handshakeMs())
            .arg(c->compressedIn() ? QStringLiteral(", deflate") : QString(), tlsNote));
    {
        int tls = 0;
        const QList<UltrapeerConnection *> ups = connectedUps();
        for (UltrapeerConnection *u : ups) if (u->encrypted()) ++tls;
        log(QStringLiteral("TLS on %1 of %2 ultrapeer links (encryption %3)").arg(tls).arg(ups.size()).arg(tlsModeName(tlsMode())));
    }
    // vendor messages we understand
    const QList<VendorKey> ours = {
        {kBEAR, 4, 1}, {kBEAR, 7, 1}, {kBEAR, 11, 1}, {kBEAR, 12, 1}, {kLIME, 21, 1}, {kLIME, 22, 2}, {kGTKG, 7, 2},
    };
    sendVendor(c, kNull, 0, 0, buildMessagesSupportedBody(ours));
    sendQrp(c, true);
    // learn our reachability: ask (at most two) ultrapeers to connect back to us
    if (!m_reachable && !c->connectBackSent) {
        int sent = 0;
        for (UltrapeerConnection *o : connectedUps()) if (o->connectBackSent) ++sent;
        if (sent < 2) askConnectBack(c);
    }
    askPushProxies(true);   // [share-gnut] the new one, and those that did not acknowledge yet
    c->send(Message::make(MsgPing, QByteArray(), 1));
    // running searches the new ultrapeer has not seen yet (first minute only)
    for (auto it = m_searches.begin(); it != m_searches.end(); ++it)
        if (!it->done && !it->full && it->started.elapsed() < 60000 && !it->sentTo.contains(c->address().key()))   // [search-1]
            sendSearch(*it, c);
    emitStatus();
    emit serversChanged();
}

void GnutellaPlugin::onConnectionClosed(UltrapeerConnection *c, const QString &reason)
{
    const bool wasConnected = c->connectedMs() > 0;
    m_conns.removeAll(c);
    if (wasConnected) {
        log(QStringLiteral("ultrapeer %1 closed: %2 (after %3 s)").arg(userText(c->id()), userText(reason)).arg(c->connectedMs() / 1000));
        // a connection that dropped quickly counts as a soft failure
        if (c->connectedMs() < 60000 && reason != QLatin1String("enough ultrapeers") &&
            reason != QLatin1String("encryption setting changed")) m_hosts.markFailure(c->address(), 300);
    } else if (!reason.startsWith(QLatin1String("handshake rejected"))) {
        m_hosts.markFailure(c->address(), 0);
    }
    m_manualConnect.remove(c->address().key());
    // [share-gnut] its push proxy leaves our browse answers (hits are made from the links connected now), and
    // the others are asked again
    if (c->pushProxyAddr.isValid()) m_browseCache.clear();
    c->deleteLater();
    askPushProxies(true);
    emitStatus();
    emit serversChanged();
    if (m_started) QTimer::singleShot(500, this, &GnutellaPlugin::maintain);
}

void GnutellaPlugin::sendQrp(UltrapeerConnection *c, bool force)
{
    if (c->state() != UltrapeerConnection::Connected) return;
    if (!force && c->qrpSentDigest == m_qrpDigest) return;
    const QList<QByteArray> msgs = m_qrp.encode(7, 4, true, 4096);
    for (const QByteArray &p : msgs) c->send(Message::make(MsgQrp, p, 1));
    c->qrpSentDigest = m_qrpDigest;
    c->qrpSentAt = nowSecs();                  // [share-gnut]
    c->qrpSentGeneration = m_qrpGeneration;
    c->qrpAcked = true;
    ++m_stats.qrpSent;
    // [share-gnut] with its generation: a file is in the tables of the links that got its generation or a later one
    log(QStringLiteral("QRP table generation %1 sent to %2: %3 slots, %4 filled, %5 messages")
            .arg(QString::number(m_qrpGeneration), userText(c->id()), QString::number(m_qrp.nslots()), QString::number(m_qrp.filled()), QString::number(msgs.size())));
}

void GnutellaPlugin::onMessage(UltrapeerConnection *c, const Message &m)
{
    switch (m.type) {
    case MsgPing: {
        // keep-alive / pong request from our ultrapeer: answer with our own pong
        if (m.hops > 1) return;
        HostPort self = selfAddress();
        qint64 kb = 0;
        for (const mx::SharedFile &f : m_shared) kb += f.size / 1024;
        GgepBlock pg;
        if (tlsAdvertised()) pg.add("TLS", QByteArray());   // [enc-1]
        Message p = Message::make(MsgPong, buildPongPayload(self, quint32(m_shared.size()), quint32(qMin<qint64>(kb, 0xffffffffLL)), pg),
                                  quint8(qMax(1, int(m.hops) + 1)), m.guid);
        c->send(p, true);
        return;
    }
    case MsgPong: {
        Pong p;
        if (!parsePong(m.payload, &p)) return;
        const HostPort h{p.ip, p.port};
        if (h.isValid() && isRoutableIp(h.ip) && m.hops > 0) {
            m_hosts.add(h, QStringLiteral("pong"));
            if (p.tls) m_hosts.setTls(h, true);   // [enc-1]
        }
        for (const HostPort &x : p.ipp) if (isRoutableIp(x.ip)) m_hosts.add(x, QStringLiteral("pong"));
        for (const HostPort &x : p.ippTls) m_hosts.setTls(x, true);
        for (const QString &u : p.hostCaches) m_hosts.addGwc(u);
        return;
    }
    case MsgBye: {
        quint16 code = 0;
        QString reason;
        parseBye(m.payload, &code, &reason);
        log(QStringLiteral("BYE from %1: %2 %3").arg(userText(c->id()), QString::number(code), userText(reason.left(100))));
        c->close(QStringLiteral("BYE %1 %2").arg(code).arg(reason.left(60)));
        return;
    }
    case MsgVendor:
        onVendor(c, m);
        return;
    case MsgPush:
        onPush(c, m);
        return;
    case MsgQuery:
        onQuery(c, m);
        return;
    case MsgQueryHit:
        onQueryHit(c, m);
        return;
    default:
        ++m_stats.droppedMessages;
        return;
    }
}

void GnutellaPlugin::onVendor(UltrapeerConnection *c, const Message &m)
{
    VendorMsg v;
    if (!parseVendor(m.payload, &v)) return;
    if (v.vendor == kNull && v.id == 0) {
        c->setSupportedVendorMessages(parseMessagesSupported(v.body));
        return;
    }
    if (v.vendor == kBEAR && v.id == 4) {              // Hops Flow
        if (!v.body.isEmpty()) c->setHopsFlow(quint8(v.body[0]));
        return;
    }
    if (v.vendor == kBEAR && v.id == 11) {             // Query Status Request (leaf-guided dynamic query)
        answerQueryStatus(c, m.guid);
        return;
    }
    if (v.vendor == kLIME && v.id == 22) {             // Push Proxy Acknowledgement
        Reader r(v.body);
        HostPort pp;
        if (v.version >= 2) { pp.ip = r.ip(); pp.port = r.u16(); }
        else { pp.ip = c->address().ip; pp.port = r.u16(); }
        if (r.ok() && pp.isValid()) {
            c->pushProxyAddr = pp;
            ++m_stats.pushProxyAcks;
            log(QStringLiteral("push proxy acknowledged by %1 (%2), %3 of %4 ultrapeers are push proxies")
                    .arg(userText(c->id()), userText(pp.toString()), QString::number(pushProxyCount()), QString::number(connectedUps().size())));
            m_browseCache.clear();
        }
        return;
    }
    // everything else (time sync, OOB acks, HEAD pings, crawler pings...) is ignored
}

void GnutellaPlugin::bootstrap()
{
    if (!m_started) return;
    // "gnutella/autoBootstrap" (wanted key, default true): false = only static / remembered hosts
    if (!setting(QStringLiteral("gnutella/autoBootstrap"), true).toBool()) return;
    const qint64 now = nowSecs();
    // UDP host caches: one ping every 5 s
    if (now - m_lastUhc >= 5 && m_udp) {
        if (CacheEntry *u = m_hosts.nextUhc(now, 300)) {
            m_lastUhc = now;
            u->lastAttempt = now;
            pingUhc(u->url);
        }
    }
    // GWebCaches: at most one request in flight, one every 15 s
    const bool needGwc = m_hosts.usableCount(now) < 50 || (connectedCount() == 0 && m_uptime.elapsed() > 20000);
    if (needGwc && m_gwcInFlight == 0 && now - m_lastGwc >= 15) {
        if (CacheEntry *g = m_hosts.nextGwc(now, 1800)) {
            m_lastGwc = now;
            g->lastAttempt = now;
            queryGwc(g->url);
        }
    }
}

void GnutellaPlugin::queryGwc(const QString &url)
{
    QUrl u(url);
    if (!u.isValid() || (u.scheme() != QLatin1String("http") && u.scheme() != QLatin1String("https"))) return;
    if (!url.endsWith(QLatin1String("/list4"))) {
        QUrlQuery q(u);
        q.addQueryItem(QStringLiteral("get"), QStringLiteral("1"));
        q.addQueryItem(QStringLiteral("hostfile"), QStringLiteral("1"));
        q.addQueryItem(QStringLiteral("net"), QStringLiteral("gnutella"));
        q.addQueryItem(QStringLiteral("client"), QString::fromLatin1(VendorCode));
        q.addQueryItem(QStringLiteral("version"), QStringLiteral(MX_VERSION_STRING));
        u.setQuery(q);
    }
    QNetworkRequest req(u);
    req.setHeader(QNetworkRequest::UserAgentHeader, m_userAgent);
    req.setTransferTimeout(20000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply *r = m_nam->get(req);
    ++m_gwcInFlight;
    connect(r, &QNetworkReply::readyRead, r, [r] { if (r->bytesAvailable() > 256 * 1024) r->abort(); });
    connect(r, &QNetworkReply::finished, this, [this, r, url] { --m_gwcInFlight; onGwcReply(r, url); r->deleteLater(); });
}

void GnutellaPlugin::onGwcReply(QNetworkReply *r, const QString &url)
{
    CacheEntry *entry = nullptr;
    for (CacheEntry &c : m_hosts.gwcs()) if (c.url == url) entry = &c;
    const QByteArray body = r->read(256 * 1024);
    int hosts = 0, caches = 0;
    if (r->error() == QNetworkReply::NoError) {
        const QList<QByteArray> lines = body.split('\n');
        for (QByteArray l : lines.mid(0, 1000)) {
            l = l.trimmed();
            if (l.isEmpty()) continue;
            QString s = QString::fromLatin1(l);
            if (s.startsWith(QLatin1String("H|"), Qt::CaseInsensitive)) {
                const HostPort h = HostPort::parse(s.section(QLatin1Char('|'), 1, 1), 0);
                if (h.isValid() && isRoutableIp(h.ip) && m_hosts.add(h, QStringLiteral("gwc"))) ++hosts;
            } else if (s.startsWith(QLatin1String("U|"), Qt::CaseInsensitive)) {
                const QString cu = s.section(QLatin1Char('|'), 1, 1);
                if (cu.startsWith(QLatin1String("http://")) && cu.size() < 200) { m_hosts.addGwc(cu); ++caches; }
            } else if (s.startsWith(QLatin1String("ERROR")) || s.startsWith(QLatin1String("i|"))) {
                continue;
            } else {
                // hostfile / GHC style: "ip:port" or "ip:port,vendor"
                const HostPort h = HostPort::parse(s.section(QLatin1Char(','), 0, 0).section(QLatin1Char(' '), 0, 0), 0);
                if (h.isValid() && isRoutableIp(h.ip) && m_hosts.add(h, QStringLiteral("gwc"))) ++hosts;
            }
        }
    }
    const bool ok = r->error() == QNetworkReply::NoError && hosts + caches > 0;
    if (entry) {
        if (ok) { entry->successes++; entry->failures = 0; entry->lastSuccess = nowSecs(); }
        else entry->failures++;
    }
    m_hosts.touch();
    if (ok) ++m_stats.gwcOk; else ++m_stats.gwcFail;
    log(QStringLiteral("GWebCache %1: %2 (%3 new hosts, %4 caches)").arg(userText(url), ok ? QStringLiteral("ok") : r->errorString().left(60))
            .arg(hosts).arg(caches));
    if (hosts > 0) QTimer::singleShot(0, this, &GnutellaPlugin::maintain);
}

void GnutellaPlugin::pingUhc(const QString &hostPort)
{
    const QString host = hostPort.section(QLatin1Char(':'), 0, 0);
    const quint16 port = quint16(hostPort.section(QLatin1Char(':'), 1, 1).toUInt());
    if (host.isEmpty() || !port) return;
    if (!m_udp) return;   // [net-2] no UDP (a proxy is set): no lookup for it either
    QPointer<GnutellaPlugin> self(this);
    QHostInfo::lookupHost(host, this, [self, hostPort, port](const QHostInfo &info) {
        if (!self || !self->m_udp) return;
        for (const QHostAddress &a : info.addresses()) {
            if (a.protocol() != QAbstractSocket::IPv4Protocol) continue;
            const quint32 ip = a.toIPv4Address();
            // e.g. 0.0.0.0 for a parked name; [net-3] a cache on the own network (private / loopback) is
            // asked as well: the user entered it
            if (!isRoutableIp(ip) && !isPrivateIp(ip)) continue;
            Message m = Message::make(MsgPing, buildUhcPingPayload(), 1);
            self->m_uhcPings.insert(m.guid, hostPort);
            if (self->m_uhcPings.size() > 64) self->m_uhcPings.erase(self->m_uhcPings.begin());
            const QByteArray dg = m.encode();
            if (self->m_udp->writeDatagram(dg, QHostAddress(ip), port) == dg.size() && self->m_ctx.limiter)   // [glue-3]
                self->m_ctx.limiter->accountExempt(mx::RateLimiter::Up, mx::Net::Gnutella, dg.size(), 0);   // [bw-2] UDP: search
            qCDebug(lcGnut).noquote() << "UHC ping to" << userText(hostPort) << userText(a.toString());
            return;
        }
        for (CacheEntry &c : self->m_hosts.uhcs()) if (c.url == hostPort) c.failures++;
    });
}

// TCP (BEAR 7) and UDP (GTKG 7 v2) connect-back requests to one ultrapeer
void GnutellaPlugin::askConnectBack(UltrapeerConnection *c)
{
    QByteArray body;
    putU16(body, m_port);
    sendVendor(c, kBEAR, 7, 1, body);
    QByteArray ub;
    putU16(ub, m_port);
    const QByteArray g = randomGuid(true);
    m_udpCbGuids.insert(g, nowSecs());
    sendVendor(c, kGTKG, 7, 2, ub, g);
    c->connectBackSent = true;
    ++m_stats.tcpConnectBacksRequested;
    if (!m_cbAskedAt.isValid()) {
        m_cbAskedAt.start();   // [diag-1]
        m_cbMissSaid = false;  // [net-612]
    }
}

// [diag-1] Connection Test
void GnutellaPlugin::recheckConnectivity()
{
    if (!m_started) return;
    int n = 0;
    m_cbAskedAt.invalidate();
    for (UltrapeerConnection *c : connectedUps()) {
        if (n++ >= 2) break;
        askConnectBack(c);
    }
}

// [iss-11] estimates: a connection with its buffers and query routing table ~96 KB, a known host ~100
// bytes, an alternate location or a servent ~120 bytes, a remembered query ~40 bytes
QList<mx::MemoryUse> GnutellaPlugin::memoryUse() const
{
    qint64 alts = 0;
    for (const auto &l : m_altLocs) alts += l.size();
    return {{QStringLiteral("Gnutella connections"), qint64(m_conns.size()), qint64(m_conns.size()) * 96 * 1024},
            {QStringLiteral("Gnutella hosts known"), qint64(m_hosts.size()), qint64(m_hosts.size()) * 100},
            {QStringLiteral("Gnutella alternate sources"), alts + m_servents.size(), (alts + m_servents.size()) * 120},
            {QStringLiteral("Gnutella queries remembered"), qint64(m_seenQueries.size()), qint64(m_seenQueries.size()) * 40}};
}

mx::PluginDiagnostics GnutellaPlugin::diagnostics() const
{
    mx::PluginDiagnostics d;
    d.valid = true;
    if (!m_started) return d;
    mx::PortBinding tcp;
    tcp.proto = QStringLiteral("TCP");
    tcp.port = m_port ? m_port : setting(QString(keys::gnutella::Port), 6346).toInt();
    tcp.ok = m_port != 0;
    tcp.error = m_port ? mx::TypedText() : (m_server ? mx::TypedText::either(m_server->errorString()) : MX_TT("not listening"));
    tcp.purpose = MX_TR("ultrapeers, uploads, push");
    d.bindings << tcp;
    mx::PortBinding udp;
    udp.proto = QStringLiteral("UDP");
    udp.port = tcp.port;
    udp.ok = m_udp && m_udp->state() == QAbstractSocket::BoundState;
    udp.error = udp.ok ? mx::TypedText() : (m_udp ? mx::TypedText::either(m_udp->errorString()) : MX_TT("not bound"));
    udp.purpose = MX_TR("host caches, UDP connect-back");
    d.bindings << udp;
    const bool asked = m_cbAskedAt.isValid();
    const qint64 waited = asked ? m_cbAskedAt.elapsed() : 0;
    if (m_reachable) {
        d.tcpIn = mx::Reach::Yes;
        d.tcpEvidence = MX_TT("incoming connection (%1)").maybe(m_reachableHow);
    } else if (asked && waited > 90000) {
        d.tcpIn = mx::Reach::No;
        d.tcpEvidence = MX_TT("asked %1 for a TCP connect-back, none arrived").arg(mx::typedNoun(m_stats.tcpConnectBacksRequested, MX_TR("ultrapeer")));
    } else if (asked) {
        d.tcpEvidence = MX_TT("waiting for the connect-back");
    }
    if (m_udpReachable) {
        d.udpIn = mx::Reach::Yes;
        d.udpEvidence = MX_TT("UDP connect-back received");
    } else if (asked && waited > 90000) {
        d.udpIn = mx::Reach::No;
        d.udpEvidence = MX_TT("no UDP connect-back arrived");
    }
    if (m_externalIp) {
        d.externalAddress = ipToString(m_externalIp);
        d.externalSeenBy = MX_TT("Gnutella ultrapeers");
    }
    d.incomingConnections = m_stats.incomingHandshakes + m_stats.incomingHttp + m_stats.connectBacks;
    {   // [enc-1] encryption row
        const TlsMode mode = tlsMode();
        const TlsStats ts = tlsStats();
        const QList<UltrapeerConnection *> ups = connectedUps();
        const int tls = encryptedLinks();
        mx::DiagItem it;
        it.id = QStringLiteral("gnutella.encryption");
        it.check = MX_TT("Encryption (TLS)");
        if (mode == TlsMode::Off) {
            it.level = mx::DiagLevel::Off;
            it.result = MX_TT("Off");
            it.details = MX_TT("plain connections (Settings, Gnutella, Encryption)");
            it.explain = MX_TT("Gnutella connections are not encrypted. Choose Prefer encryption to use TLS where the other side can.");
        } else if (!m_tls) {
            it.level = mx::DiagLevel::Broken;
            it.result = MX_TT("Not available");
            it.details = mx::TypedText::either(m_tlsError);
            it.explain = MX_TT("TLS could not be set up, so Gnutella connections are plain%1.")
                             .arg(mode == TlsMode::Require ? MX_TT(" (and, with Require encryption, refused)") : mx::TypedText());
        } else {
            it.result = ups.isEmpty() ? MX_TT("No ultrapeer links yet")
                                      : MX_TT("TLS on %1 of %2").num(tls).arg(mx::typedNoun(int(ups.size()), MX_TR("ultrapeer link")));
            QList<mx::TypedText> parts;
            if (ts.outAttempts) parts << /*: Connection Test, Gnutella, Encryption (TLS). %n: outgoing connections set up with TLS; %1: all outgoing connections that tried TLS */ MX_TN("outgoing TLS %n of %1 worked", "outgoing TLS %n of %1 worked", ts.outOk).num(ts.outAttempts);
            if (ts.outFallback) parts << /*: Connection Test, Gnutella, Encryption (TLS): outgoing connections that went on without encryption */ MX_TN("%n fell back to plain", "%n fell back to plain", ts.outFallback);
            if (ts.outFailed) parts << /*: Connection Test, Gnutella, Encryption (TLS): outgoing connections given up because they could not be encrypted (Require encryption) */ MX_TN("%n refused (not encrypted)", "%n refused (not encrypted)", ts.outFailed);
            if (ts.inOk) parts << /*: Connection Test, Gnutella, Encryption (TLS): incoming connections with TLS */ MX_TN("%n incoming TLS", "%n incoming TLS", ts.inOk);
            if (ts.inRefused) parts << /*: Connection Test, Gnutella, Encryption (TLS): incoming connections without encryption that were refused (Require encryption) */ MX_TN("%n incoming plain refused", "%n incoming plain refused", ts.inRefused);
            parts << MX_TN("%n known host offers TLS", "%n known hosts offer TLS", m_hosts.tlsCount());
            it.details = mx::typedList(parts);
            // yellow only when TLS is required and nothing works; with "prefer" plain links are
            // the expected result where the other side has no TLS
            if (tls > 0 || ts.outOk > 0 || ts.inOk > 0) it.level = mx::DiagLevel::Ok;
            else if (mode == TlsMode::Require && (ts.outAttempts > 0 || m_uptime.elapsed() > 120000)) it.level = mx::DiagLevel::Limited;
            else it.level = ups.isEmpty() ? mx::DiagLevel::Unknown : mx::DiagLevel::Ok;
            it.explain = MX_TT("TLS is %1. It hides the content of Gnutella connections from simple filtering by a provider. "
                                        "Peers do not check certificates (nobody on Gnutella has a verifiable identity), it does not "
                                        "hide your IP address and it is not anonymity. UDP (host caches, connect-back) stays plain.%2")
                             .ours(tlsModeName(mode))
                             .arg(mode == TlsMode::Require ? MX_TT(" Require encryption finds fewer hosts and sources: most Gnutella peers do not offer TLS.")
                                                           : mx::TypedText());
        }
        d.items << it;
    }
    for (const QString &u : setting(QString(keys::gnutella::GWebCaches), QStringList()).toStringList()) {
        const QString h = QUrl(u).host();
        if (!h.isEmpty() && !d.hosts.contains(h)) d.hosts << h;
    }
    return d;
}

void GnutellaPlugin::onUdpReadyRead()
{
    while (m_udp && m_udp->hasPendingDatagrams()) {
        QHostAddress from;
        quint16 fromPort = 0;
        const qint64 sz = m_udp->pendingDatagramSize();
        if (sz <= 0 || sz > 65536) { m_udp->readDatagram(nullptr, 0); continue; }
        QByteArray d(int(sz), Qt::Uninitialized);
        m_udp->readDatagram(d.data(), sz, &from, &fromPort);
        if (mx::consumeProbeDatagram(d)) continue;   // [diag-1] overlay port probe
        if (m_ctx.limiter) m_ctx.limiter->accountExempt(mx::RateLimiter::Down, mx::Net::Gnutella, d.size(), 0);   // [glue-3] [bw-2] UDP: search
        Framer f;
        f.feed(d);
        Message m;
        if (!f.next(&m)) continue;
        if (m.type == MsgPong) {
            const QString uhc = m_uhcPings.take(m.guid);
            Pong p;
            if (!parsePong(m.payload, &p)) continue;
            int added = 0;
            for (const HostPort &h : p.ipp) if (isRoutableIp(h.ip) && m_hosts.add(h, QStringLiteral("uhc"))) ++added;
            for (const HostPort &h : p.ippTls) m_hosts.setTls(h, true);   // [enc-1] IPP_TLS
            const HostPort ph{p.ip, p.port};
            if (ph.isValid() && isRoutableIp(ph.ip) && p.ultrapeer) {
                m_hosts.add(ph, QStringLiteral("uhc"));
                if (p.tls) m_hosts.setTls(ph, true);
            }
            if (!uhc.isEmpty()) {
                ++m_stats.uhcReplies;
                for (CacheEntry &c : m_hosts.uhcs())
                    if (c.url == uhc) { c.successes++; c.failures = 0; c.lastSuccess = nowSecs(); }
                log(QStringLiteral("UDP host cache %1: %2 hosts (%3 new)").arg(userText(uhc), QString::number(p.ipp.size()), QString::number(added)));
                if (added) QTimer::singleShot(0, this, &GnutellaPlugin::maintain);
            }
        } else if (m.type == MsgPing) {
            if (m_udpCbGuids.contains(m.guid)) {
                m_udpCbGuids.remove(m.guid);
                if (!m_udpReachable) log(QStringLiteral("UDP connect-back received from %1: UDP is reachable").arg(userText(from.toString()))
);
                m_udpReachable = true;
            }
        }
    }
}

} // namespace mx::gnut

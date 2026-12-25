// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed2k_core.h"
#include "ed2k_io.h"
#include "ed2k_opcodes.h"
#include "ed2k_peer.h"
#include "ed2k_search.h"
#include "ed2k_server.h"
#include "ed2k_source.h"
#include "ed2k_upload.h"
#include "mx/ed3k_links.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSaveFile>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkDatagram>
#include <QtNetwork/QNetworkInterface>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QUdpSocket>

#include <algorithm>

#include "mx/log_text.h"
#include "mx/net_policy.h"
#include "mx/ui_text.h"

namespace mx::ed2k {

static constexpr qint64 kSxReaskMs = SOURCEEXCHANGE_REASK_MS;   // eMule SOURCECLIENTREASKS: a client, a rare file
// [share-ed2k] round 2 eMule's other source exchange times (opcodes.h, DownloadClient.cpp IsSourceRequestAllowed)
static constexpr qint64 kSxCommonMs = 4 * kSxReaskMs;              // * MINCOMMONPENALTY: a client, a common file
static constexpr qint64 kSxFileMs = 5LL * 60 * 1000;               // SOURCECLIENTREASKF: a file, from anyone
static constexpr qint64 kSxLatencyMs = 22050;                      // CONNECTION_LATENCY
static constexpr int kSxRareFile = 50;                             // RARE_FILE (sources)
static constexpr qint64 kEarlyKeepMs = 6LL * 3600 * 1000;   // how long an early ask stays counted without a regular ask

Ed2kCore::Ed2kCore(QObject *parent) : QObject(parent)
{
    m_clock.start();
    m_pacer = new UploadPacer(this);   // [slots-615] the one retry of the upload limit of every peer connection
    m_tick.setInterval(1000);
    connect(&m_tick, &QTimer::timeout, this, &Ed2kCore::tick);
}

Ed2kCore::~Ed2kCore()
{
    if (m_running) stopBase();
}

void Ed2kCore::init(const mx::PluginContext &ctx)
{
    if (m_inited) return;
    m_inited = true;
    m_ctx = ctx;
    m_cfg.s = ctx.settings;
    m_dataDir = ctx.dataDir.isEmpty() ? QDir(ctx.profileDir).filePath(QStringLiteral("ed2k")) : ctx.dataDir;
    QDir().mkpath(m_dataDir);
    // user hash: persistent identity
    // persistent identity: ed2k/userHash (schema, hex) mirrored in <dataDir>/userhash.dat
    m_userHash = fromHex(m_cfg.str(QStringLiteral("ed2k/userHash"), QString()), 16);
    QFile f(QDir(m_dataDir).filePath(QStringLiteral("userhash.dat")));
    if (m_userHash.size() != 16 && f.open(QIODevice::ReadOnly)) { m_userHash = f.read(16); f.close(); }
    // [ed3k-12] a new profile with ed3k on: the hash derived from its ed3k node ID (Protocol.md 14.2), so that eD2k
    // users who also run ed3k find it there; an existing hash stays (credits)
    if (m_userHash.size() != 16 && m_cfg.b(QStringLiteral("ed3k/enabled"), false))
        m_userHash = ed3kjoin::derivedUserHash(ctx.profileDir);
    if (m_userHash.size() != 16) m_userHash = generateUserHash();
    if (!f.exists()) {
        QSaveFile out(f.fileName());
        if (out.open(QIODevice::WriteOnly)) { out.write(m_userHash); out.commit(); }
    }
    if (ctx.settings && fromHex(ctx.settings->value(QStringLiteral("ed2k/userHash")).toString(), 16) != m_userHash)
        ctx.settings->setValue(QStringLiteral("ed2k/userHash"), toHex(m_userHash));
    if (!m_servers) {
        m_servers = new ServerManager(this);
        connect(m_servers, &ServerManager::changed, this, &Ed2kCore::serversChanged);
        connect(m_servers, &ServerManager::connectedChanged, this, [this] {
            // new server: ask it for sources of every running download right away
            for (DownloadCtx &d : m_downloads) d.nextServerAskMs = 0;
            emit statusChanged();
        });
        connect(m_servers, &ServerManager::searchHits, this, &Ed2kCore::searchHits);
        connect(m_servers, &ServerManager::searchDone, this, &Ed2kCore::searchDone);
        connect(m_servers, &ServerManager::searchCut, this, &Ed2kCore::searchCut);   // [iss-2]
        connect(m_servers, &ServerManager::sourcesFound, this,
                [this](const QByteArray &h, const QList<PeerDescriptor> &l, const QString &o) { addSources(h, l, o); });
        connect(m_servers, &ServerManager::callbackRequested, this, &Ed2kCore::onCallbackRequested);
        connect(m_servers, &ServerManager::log, this, &Ed2kCore::log);
        connect(m_servers, &ServerManager::serverMessage, this, &Ed2kCore::serverMessage);   // [glue-2]
    }
    if (!m_uploads) {
        m_uploads = new UploadManager(this);
        if (m_ctx.uploadSlots)   // [net-3] a slot of the shared pool came free: the queue may move
            connect(m_ctx.uploadSlots, &mx::UploadSlots::slotsFreed, m_uploads, [u = m_uploads] { u->slotsFreed(); });
    }
    m_servers->load();
    loadState();
}

QString Ed2kCore::nick() const
{
    QString n = m_cfg.str(QStringLiteral("other/defaultLogin"), QString());
    if (n.isEmpty()) n = m_ctx.screenName;
    if (n.isEmpty()) n = QStringLiteral("OctoMX user");
    return n.left(50);
}

QString Ed2kCore::clientName() const
{
    const QString name = m_ctx.clientName.isEmpty() ? QStringLiteral("OctoMX") : m_ctx.clientName;
    const QString ver = m_ctx.clientVersion.isEmpty() ? QStringLiteral(MX_VERSION_STRING) : m_ctx.clientVersion;
    return name + QLatin1Char(' ') + ver;
}

quint32 Ed2kCore::emuleVersionTag() const
{
    // Compatible-client byte 0x4D ('M'): not one of the known eMule-family ids, so other clients show
    // us as "eMule Compat" plus our CT_MOD_VERSION string "OctoMX <MX_VERSION_STRING>" (e.g. 5.1).
    const QStringList v = (m_ctx.clientVersion.isEmpty() ? QStringLiteral(MX_VERSION_STRING) : m_ctx.clientVersion)
                              .split(QLatin1Char('.'));
    const quint32 maj = v.value(0).toUInt() & 0x7F, min = v.value(1).toUInt() & 0x7F, upd = v.value(2).toUInt() & 0x07;
    return (0x4Du << 24) | (maj << 17) | (min << 10) | (upd << 7);
}

qint64 Ed2kCore::peerConnectTimeoutMs() const
{
    // [net-2] "Connection attempts timeout after" (Internet Connection, Outgoing) for eD2k peers too
    return qint64(qBound(5, m_cfg.i(QStringLiteral("connection/connectTimeoutSec"), 25), 300)) * 1000;
}

mx::UploadSlots *Ed2kCore::slotPool() const
{
    return m_ctx.uploadSlots && m_cfg.i(QStringLiteral("ed2k/uploadSlots"), 0) <= 0 ? m_ctx.uploadSlots : nullptr;
}

int Ed2kCore::uploadSlots() const
{
    // ed2k/uploadSlots (schema default 0 = use the global transfers/maxUploads) [glue-2]
    const int global = m_cfg.i(QStringLiteral("transfers/maxUploads"), 3);
    const int own = m_cfg.i(QStringLiteral("ed2k/uploadSlots"), 0);
    return qBound(1, own > 0 ? own : (global > 0 ? global : 3), 50);
}

bool Ed2kCore::rateAllowsSlot(int running) const
{
    const int limit = m_ctx.limiter ? m_ctx.limiter->limitBps(mx::RateLimiter::Up) : 0;
    if (limit <= 0 || running < 2) return true;
    const int others = m_ctx.limiter->wantingFlows(mx::RateLimiter::Up, mx::Net::ED2K);
    return qint64(limit) >= qint64(running + others + 1) * minSlotBps(limit);
}

QNetworkAccessManager *Ed2kCore::nam()
{
    if (!m_nam) m_nam = new QNetworkAccessManager(this);
    mx::netpolicy::applyTo(m_nam, m_cfg.s);   // [net-2] server.met / nodes.dat: proxy or adapter
    return m_nam;
}

QNetworkReply *Ed2kCore::getList(QNetworkRequest req)
{
    if (!mx::netpolicy::allowedTarget(req.url().host())) {
        log(QStringLiteral("list %1 not fetched: not this computer (MX_LOOPBACK_ONLY)").arg(userText(req.url().toString())));
        return nullptr;
    }
    if (!mx::netpolicy::loopbackOnly()) return nam()->get(req);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    QNetworkReply *r = nam()->get(req);
    connect(r, &QNetworkReply::redirected, r, [this, r](const QUrl &to) {
        if (mx::netpolicy::allowedTarget(to.host())) { emit r->redirectAllowed(); return; }
        log(QStringLiteral("list redirected to %1: not followed, not this computer (MX_LOOPBACK_ONLY)").arg(userText(to.toString())));
        r->abort();
    });
    return r;
}

bool Ed2kCore::bindListener()
{
    if (!m_listener) {
        m_listener = new QTcpServer(this);
        m_listener->setMaxPendingConnections(50);
        connect(m_listener, &QTcpServer::newConnection, this, &Ed2kCore::onNewConnection);
        mx::netpolicy::keepAccepting(m_listener, QStringLiteral("TCP listener"), [this](const QString &t) { log(t); });   // [iss-11] #37
    }
    // schema key ed2k/tcpPort (mx/settings_keys.h) [glue-2: the old ed2k/port alias was dropped]
    const quint16 want = quint16(qBound(0, m_cfg.i(QStringLiteral("ed2k/tcpPort"), 4662), 65535));
    // [net-2] on the chosen adapter only; not at all while a proxy is set
    bool may = true;
    QString why;
    const QHostAddress on = mx::netpolicy::listenAddress(m_cfg.s, &may, &why);
    if (!may) {
        log(QStringLiteral("not listening for TCP: %1").arg(mx::netpolicy::forLog(m_cfg.s, why)));
        m_tcpError = mx::TypedText::either(why);   // a text of netpolicy
        m_tcpPort = want ? want : 4662;
        return false;
    }
    for (int k = 0; k < 10; ++k) {
        const quint16 p = want ? quint16(want + k) : 0;
        if (m_listener->listen(on, p)) {
            m_tcpPort = m_listener->serverPort();
            m_tcpError = k > 0 ? MX_TT("port %1 busy, using %2").num(want).num(m_tcpPort) : mx::TypedText();
            if (k > 0) log(QStringLiteral("TCP port %1 busy, listening on %2").arg(want).arg(m_tcpPort));
            return true;
        }
    }
    log(QStringLiteral("cannot listen for TCP: %1").arg(m_listener->errorString()));
    m_tcpError = mx::TypedText::either(m_listener->errorString());
    m_tcpPort = want ? want : 4662;
    return false;
}

void Ed2kCore::acquire(int facade)
{
    if (!m_inited) return;
    const int before = m_facades;
    m_facades |= facade;
    if (!m_running) startBase();
    if ((facade & FacadeEd2k) && !(before & FacadeEd2k)) {
        m_servers->start();
        emit statusChanged();
    }
}

void Ed2kCore::release(int facade)
{
    const int before = m_facades;
    m_facades &= ~facade;
    if ((before & FacadeEd2k) && !(m_facades & FacadeEd2k) && m_servers) m_servers->stop();
    if (m_facades == 0 && m_running) stopBase();
    else emit statusChanged();
}

void Ed2kCore::startBase()
{
    if (m_running) return;
    m_running = true;
    // schema: ed2k/obfuscation (supported + requested), ed2k/requireObfuscation
    m_cryptSupported = m_cfg.b(QStringLiteral("ed2k/obfuscation"), true);
    m_cryptRequested = m_cryptSupported;
    m_cryptRequired = m_cryptSupported && m_cfg.b(QStringLiteral("ed2k/requireObfuscation"), false);
    m_allowLan = m_cfg.b(QStringLiteral("ed2k/allowLan"), false);
    m_listening = bindListener();
    if (!m_udp) {
        m_udp = new QUdpSocket(this);
        connect(m_udp, &QUdpSocket::readyRead, this, &Ed2kCore::onUdpReadyRead);
    }
    if (m_udp->state() != QAbstractSocket::BoundState) {
        // one UDP socket for eD2k client UDP and Kad (as eMule): ed2k/udpPort, else kad/udpPort
        const int kadUdp = m_cfg.i(QStringLiteral("kad/udpPort"), 4672);
        const quint16 up = quint16(qBound(0, m_cfg.i(QStringLiteral("ed2k/udpPort"), kadUdp), 65535));
        m_wantUdp = up;
        m_udpError.clear();
        // [net-2] on the chosen adapter; no UDP at all while a proxy is set (eD2k UDP and Kad off)
        QString why;
        if (!mx::netpolicy::udpAllowed(m_cfg.s, &why)) {
            m_udpError = mx::TypedText::either(why);   // a text of netpolicy
            log(QStringLiteral("no UDP: %1").arg(mx::netpolicy::forLog(m_cfg.s, why)));
        } else if (!mx::netpolicy::bindUdp(m_udp, m_cfg.s, up, &why)) {
            m_udpError = MX_TT("port %1: %2").num(up).maybe(why);
            if (!mx::netpolicy::bindUdp(m_udp, m_cfg.s, 0, &why))
                log(QStringLiteral("cannot bind UDP: %1").arg(mx::netpolicy::forLog(m_cfg.s, why)));
        }
        m_udpPort = m_udp->localPort();
    }
    // we answer eMule client UDP (OP_REASKFILEPING) from now on: announce UDP version 4
    m_caps.udpPort = m_udp->state() == QAbstractSocket::BoundState ? m_udp->localPort() : 0;
    m_tick.start();
    log(QStringLiteral("eD2k engine started: TCP %1%2, UDP %3, user hash %4").arg(m_tcpPort)
            .arg(m_listening ? QString() : QStringLiteral(" (not listening)")).arg(m_udpPort).arg(toHex(m_userHash)));
    emit statusChanged();
}

void Ed2kCore::stopBase()
{
    if (!m_running) return;
    m_running = false;
    m_tick.stop();
    flushDropLines(true);   // [iss-11] N1 the callbacks dropped since the last line
    m_servers->stop();
    m_uploads->stop();
    // transfers that still run while the network stops (it was switched off): like a stop by the user,
    // the source is asked at once at the next start (noted here: the connections report their end later)
    for (const auto &src : std::as_const(m_sources))
        if (src && src->transferring()) noteUserStop(src->peer().key(), src->fileHash());
    for (auto &p : m_pendingConnects) if (p) p->close(QStringLiteral("stopping"));
    m_pendingConnects.clear();
    const auto peers = m_peers;
    for (auto &p : peers) if (p) p->close(QStringLiteral("stopping"));
    if (m_listener) m_listener->close();
    if (m_udp) m_udp->close();
    m_caps.udpPort = 0;
    m_listening = false;
    saveState();
    emit statusChanged();
}

quint32 Ed2kCore::clientId() const { auto *c = m_servers ? m_servers->current() : nullptr; return c ? c->clientId() : 0; }
bool Ed2kCore::lowId() const { const quint32 id = clientId(); return id == 0 || isLowId(id); }
quint32 Ed2kCore::serverIp() const { auto *c = m_servers ? m_servers->current() : nullptr; return c ? c->info().ip : 0; }
quint16 Ed2kCore::serverPort() const { auto *c = m_servers ? m_servers->current() : nullptr; return c ? c->info().port : 0; }
quint32 Ed2kCore::publicIp() const { auto *c = m_servers ? m_servers->current() : nullptr; return c ? c->reportedIp() : 0; }

// [iss-6] the core writes the line to the log (NetworkManager): writing it here too put it there twice
// (the eD2k core also serves the Kad plugin: the prefix says which network a line is about)
void Ed2kCore::log(const QString &text) { emit logMessage(QStringLiteral("eD2k: ") + text); }

// ---------------------------------------------------------------- UDP
bool Ed2kCore::sendUdp(quint32 ip, quint16 port, const QByteArray &d)
{
    if (!m_udp || m_udp->state() != QAbstractSocket::BoundState) return false;
    if (!mx::netpolicy::allowedTarget(QHostAddress(ipToHostOrder(ip)))) {   // [iss-11] tests: this computer only
        if (!m_udpRefusedSaid) {   // G-2 said once (Kad sends many)
            m_udpRefusedSaid = true;
            log(QStringLiteral("UDP to %1 not sent: not this computer (MX_LOOPBACK_ONLY); further ones not logged").arg(userText(ipToString(ip))));
        }
        return false;
    }
    const bool ok = m_udp->writeDatagram(d, QHostAddress(ipToHostOrder(ip)), port) == d.size();
    if (ok) accountUdp(mx::RateLimiter::Up, d);
    return ok;
}

quint16 Ed2kCore::udpLocalPort() const { return m_udp ? m_udp->localPort() : 0; }

void Ed2kCore::onUdpReadyRead()
{
    for (int n = 0; n < 128 && m_udp->hasPendingDatagrams(); ++n) {
        const QNetworkDatagram dg = m_udp->receiveDatagram(65536);
        const QByteArray d = dg.data();
        accountUdp(mx::RateLimiter::Down, d);
        if (mx::consumeProbeDatagram(d)) continue;   // [diag-1] overlay port probe
        if (d.size() < 2) continue;
        const quint32 ip = ipFromHostOrder(dg.senderAddress().toIPv4Address());
        const quint16 port = quint16(dg.senderPort());
        const quint8 b0 = quint8(d[0]);
        if (b0 == PROT_EDONKEY) { m_servers->handleUdp(ip, port, d); continue; }
        emit udpDatagram(ip, port, d);
        if (b0 == PROT_EMULE) { handleClientUdp(ip, port, d, false); continue; }
        if (b0 == PROT_KAD || b0 == PROT_KADPACK) { emit kadDatagram(ip, port, d, false, 0, 0); continue; }
        // obfuscated: eD2k client UDP keyed by our user hash, or Kad keyed by our KadID / verify key
        const kad::Deobfuscated r = deobfuscator ? deobfuscator(ip, d) : kad::deobfuscate(d, nullptr, m_userHash, ip, 0);
        if (!r.obfuscated || r.plain.size() < 2) continue;   // junk, or server-obfuscated UDP (not supported)
        const quint8 p0 = quint8(r.plain[0]);
        if (p0 == PROT_EMULE && !r.kad) handleClientUdp(ip, port, r.plain, true);
        else if ((p0 == PROT_KAD || p0 == PROT_KADPACK) && r.kad) emit kadDatagram(ip, port, r.plain, true, r.receiverVerifyKey, r.senderVerifyKey);
    }
}

void Ed2kCore::accountUdp(int dir, const QByteArray &d)
{
    // [glue-3] UDP payload bytes for the bandwidth graph; Kad packets by their protocol
    // byte; obfuscated ones (mostly Kad) count as Kad while the Kad facade runs
    if (!m_ctx.limiter || d.isEmpty()) return;
    const quint8 b0 = quint8(d[0]);
    mx::Net net = mx::Net::ED2K;
    if (b0 == PROT_KAD || b0 == PROT_KADPACK) net = mx::Net::Kad;
    else if (b0 != PROT_EDONKEY && b0 != PROT_EMULE) net = facadeActive(FacadeKad) ? mx::Net::Kad : mx::Net::ED2K;
    // [bw-2] UDP: server searches and source queries, Kad, reasks: never charged to the transfer limits
    m_ctx.limiter->accountExempt(mx::RateLimiter::Dir(dir), net, d.size(), 0);
}

bool Ed2kCore::sendClientUdp(quint32 ip, quint16 port, quint8 opcode, const QByteArray &payload, const QByteArray &uh)
{
    QByteArray d;
    d.reserve(payload.size() + 2);
    d.append(char(PROT_EMULE)).append(char(opcode)).append(payload);
    const quint32 pub = m_kad.ip ? m_kad.ip : publicIp();
    if (uh.size() == 16 && pub && m_cryptSupported) {
        const QByteArray o = kad::obfuscateEd2k(d, uh, pub);
        if (!o.isEmpty()) d = o;
    }
    return sendUdp(ip, port, d);
}

void Ed2kCore::handleClientUdp(quint32 ip, quint16 port, const QByteArray &plain, bool obfuscated)
{
    if (plain.size() < 2 || plain.size() > 4096) return;
    const quint8 op = quint8(plain[1]);
    const QByteArray payload = plain.mid(2);
    switch (op) {
    case OP_REASKFILEPING:
        if (m_uploads) m_uploads->handleUdpReask(ip, port, payload, obfuscated);
        return;
    case OP_REASKACK:
    case OP_FILENOTFOUND:
    case OP_QUEUEFULL:
        for (const auto &s : std::as_const(m_sources))
            if (s && s->awaitingUdpAnswer(ip, port)) { s->udpAnswer(op, payload); return; }
        return;
    case OP_DIRECTCALLBACKREQ: {
        // a downloader wants us (firewalled, UDP open) to connect to it. [iss-11] N1 only when we offer it: Kad
        // running, firewalled for TCP, UDP open and verified (that is when our sources say "direct callback");
        // eMule checks Kad running and firewalled
        if (!m_kad.running || !m_kad.tcpFirewalled || !m_kad.directCallback) return;
        const qint64 now = nowMs();
        // [iss-11] H1 one per address in 3 minutes, as eMule (ClientList::AllowCalbackRequest)
        if (now - m_directCallbackLog.value(ip, -3600000) < 180000) {
            logDropped(Asker::Direct, QStringLiteral("direct callback request from %1 dropped: asked again within 3 minutes").arg(userText(ipToString(ip))));
            return;
        }
        m_directCallbackLog.insert(ip, now);
        if (m_directCallbackLog.size() > 2000) {   // the oldest half goes
            QList<qint64> t = m_directCallbackLog.values();
            std::nth_element(t.begin(), t.begin() + t.size() / 2, t.end());
            const qint64 mid = t[t.size() / 2];
            for (auto it = m_directCallbackLog.begin(); it != m_directCallbackLog.end();)
                it = it.value() < mid ? m_directCallbackLog.erase(it) : std::next(it);
        }
        Reader r(payload);
        PeerDescriptor d;
        d.ip = ip;
        d.port = r.u16();
        d.userHash = r.hash16();
        d.cryptOptions = r.u8() & 0x07;
        if (!r.ok() || !d.port || !acceptableSourceIp(ip)) return;
        connectPeerNow(d, Asker::Direct, "direct callback request");   // logs what it did
        return;
    }
    default:
        return;   // OP_REASKCALLBACKUDP (we never act as buddy for UDP re-asks), OP_PORTTEST, unknown
    }
}

quint32 Ed2kCore::helloClientId() const
{
    if (m_kad.connected && !m_kad.tcpFirewalled && m_kad.ip) return m_kad.ip;   // trust Kad above eD2k (as aMule)
    if (const quint32 id = clientId()) return id;
    if (m_kad.connected) return 1;                                             // firewalled Kad client
    return 0;
}

bool Ed2kCore::canAcceptIncoming() const
{
    if (!m_listening) return false;
    if (clientId() && !lowId()) return true;
    return m_kad.connected && !m_kad.tcpFirewalled;
}

bool Ed2kCore::sendDirectCallback(const PeerDescriptor &peer)
{
    if (!peer.directCallback || !peer.ip || !peer.kadPort || !canAcceptIncoming()) return false;
    Writer w(19);
    w.u16(m_tcpPort).hash16(m_userHash);
    w.u8(quint8((m_cryptSupported ? 1 : 0) | (m_cryptRequested ? 2 : 0) | (m_cryptRequired ? 4 : 0)));
    return sendClientUdp(peer.ip, peer.kadPort, OP_DIRECTCALLBACKREQ, w.data(), (peer.cryptOptions & 1) ? peer.userHash : QByteArray());
}

// ---------------------------------------------------------------- peers
bool Ed2kCore::isOwnAddress(quint32 ip, quint16 port) const
{
    if (port != m_tcpPort) return false;
    if (ip == publicIp() && ip) return true;
    return isLoopbackIp(ip) && !m_allowLan;
}

bool Ed2kCore::isSelfPeer(const PeerDescriptor &p) const
{
    if (p.userHash.size() == 16 && p.userHash == m_userHash) return true;
    if (p.needsKadCallback()) return false;   // a firewalled Kad source: known only by its user hash
    if (p.isLowId()) {
        const ServerConnection *c = m_servers ? m_servers->current() : nullptr;
        return c && isLowId(c->clientId()) && p.lowId == c->clientId() && p.serverIp == c->info().ip;
    }
    if (!p.ip || p.port != m_tcpPort) return false;
    if (p.ip == publicIp() || p.ip == m_kad.ip) return true;
    if (ipToString(p.ip).startsWith(QLatin1String("127."))) return true;   // loopback: always this computer (wine lists no loopback interface)
    const qint64 now = nowMs();
    if (m_localIpsAtMs < 0 || now - m_localIpsAtMs > 60000) {
        m_localIpsAtMs = now;
        m_localIps.clear();
        for (const QHostAddress &a : QNetworkInterface::allAddresses())
            if (a.protocol() == QAbstractSocket::IPv4Protocol) m_localIps.insert(ipFromString(a.toString()));
    }
    return m_localIps.contains(p.ip);
}

bool Ed2kCore::acceptableSourceIp(quint32 ip) const
{
    if (!ip) return false;
    if (m_allowLan) return (ip & 0xFF) != 0 && (ip & 0xFF) < 224;
    return isRoutableIp(ip);
}

PeerConnection *Ed2kCore::connectPeer(const PeerDescriptor &d, bool allowObf)
{
    const int maxConn = qBound(10, m_cfg.i(QStringLiteral("ed2k/maxConnections"), 100), 2000);
    if (m_peers.size() >= maxConn) return nullptr;
    auto *conn = new Ed2kConnection();
    conn->setPolicySettings(m_cfg.s);   // [net-2] proxy / adapter
    auto *pc = new PeerConnection(this, conn, true, this);
    pc->setProperty("mxAllowObf", allowObf);
    pc->setProperty("mxIp", d.ip);
    pc->setProperty("mxPort", d.port);
    pc->setProperty("mxHash", d.userHash);
    pc->setProperty("mxCrypt", d.cryptOptions);
    pc->setProperty("mxAskedMs", nowMs());   // [iss-14] the connect timeout counts from here, the line included
    adoptPeer(pc);
    m_pendingConnects.append(pc);
    QMetaObject::invokeMethod(this, [this] { startPendingConnects(); }, Qt::QueuedConnection);
    return pc;
}

PeerConnection *Ed2kCore::connectedPeer(const QByteArray &userHash, quint32 ip, quint16 port) const
{
    if (!ip) return nullptr;
    for (const auto &p : std::as_const(m_peers)) {
        if (!p || !p->isOpen() || !p->handshakeDone() || p->ip() != ip) continue;
        if (userHash.size() == 16 ? p->info().userHash == userHash : (!port || p->listenPort() == port)) return p;
    }
    return nullptr;
}

PeerConnection *Ed2kCore::connectingPeer(const QByteArray &userHash, quint32 ip, quint16 port) const
{
    if (!ip) return nullptr;
    for (const auto &p : std::as_const(m_peers)) {
        if (!p || !p->outgoing() || p->handshakeDone() || p->property("mxIp").toUInt() != ip) continue;
        if (!p->isOpen() && !m_pendingConnects.contains(p)) continue;   // closed, or not started and not in the line
        const QByteArray h = p->property("mxHash").toByteArray();
        const quint16 to = quint16(p->property("mxPort").toUInt());
        if (userHash.size() == 16 && h.size() == 16 ? h == userHash : (!port || to == port)) return p;
    }
    return nullptr;
}

Ed2kCore::TableCounts Ed2kCore::tableCounts() const
{
    TableCounts t;
    for (const auto &p : std::as_const(m_peers)) {
        if (!p) continue;
        ++t.all;
        if (p->property("mxPriority").toBool()) ++t.priority;
        if (!p->handshakeDone()) ++(p->outgoing() ? t.connecting : t.hello);
        else if (p->downloadSink()) ++t.download;
        else if (p->uploadRole) ++t.upload;
        else ++t.other;
    }
    return t;
}

QString Ed2kCore::tableText() const
{
    const TableCounts t = tableCounts();
    return QStringLiteral("%1 of %2: %3 connecting, %4 in the hello, %5 with a source, %6 uploading, %7 other; %8 of them callbacks")
        .arg(QString::number(t.all), QString::number(qBound(10, m_cfg.i(QStringLiteral("ed2k/maxConnections"), 100), 2000)),
             QString::number(t.connecting), QString::number(t.hello), QString::number(t.download), QString::number(t.upload),
             QString::number(t.other), QString::number(t.priority));
}

PeerConnection *Ed2kCore::connectPeerNow(const PeerDescriptor &d, Asker who, const char *what, QString *why)
{
    // the budgets (see the header): per asker {starts in 5 s, half-open}, and per group
    struct Budget { int per5s, halfOpen; };
    static const Budget kOwn[] = {{12, 5}, {12, 5}, {10, 8}, {1000000, kPriorityHalfOpen}};   // Server, Direct, Buddy, Own
    const bool asked = who == Asker::Server || who == Asker::Direct;
    const qint64 now = nowMs();
    auto startsIn5s = [this, now](Asker a) {
        QList<qint64> &l = m_askerStarts[int(a)];
        while (!l.isEmpty() && now - l.first() >= 5000) l.removeFirst();
        return int(l.size());
    };
    const int maxConn = qBound(10, m_cfg.i(QStringLiteral("ed2k/maxConnections"), 100), 2000);
    int halfOpenMine = 0, halfOpenGroup = 0, openMine = 0;
    for (const auto &p : std::as_const(m_peers)) {
        if (!p || !p->property("mxPriority").toBool()) continue;
        const Asker a = Asker(p->property("mxAsker").toInt());
        if (a == who) ++openMine;
        if (p->handshakeDone()) continue;
        if (a == who) ++halfOpenMine;
        if ((a == Asker::Server || a == Asker::Direct) == asked) ++halfOpenGroup;
        if (p->property("mxIp").toUInt() == d.ip && quint16(p->property("mxPort").toUInt()) == d.port) {
            if (why) *why = QStringLiteral("a connection to that address is already being made");
            if (who != Asker::Own)
                logDropped(who, QStringLiteral("%1 to %2:%3 dropped: a connection to that address is already being made")
                                    .arg(QString::fromLatin1(what), userText(ipToString(d.ip)), QString::number(d.port)));
            return nullptr;
        }
    }
    const int mine5s = startsIn5s(who);
    const int group5s = asked ? startsIn5s(Asker::Server) + startsIn5s(Asker::Direct) : 0;
    QString no;
    if (!m_running) no = QStringLiteral("eD2k is stopped");
    else if (int(m_peers.size()) >= maxConn + (asked ? kPriorityOverCap / 2 : kPriorityOverCap))   // half kept for ours
        no = QStringLiteral("%1 connections open, the limit is %2 plus %3 for these").arg(QString::number(m_peers.size()), QString::number(maxConn),
                                                                                         QString::number(asked ? kPriorityOverCap / 2 : kPriorityOverCap));
    // [iss-11] N1-a of the room over the limit for the callbacks asked by others, each kind holds at most half: open
    // server callbacks can never keep the direct ones out, nor the other way round
    else if (asked && int(m_peers.size()) >= maxConn && openMine >= kPriorityOverCap / 4)
        no = QStringLiteral("%1 connections open, the limit is %2, and %3 of these are open already (at most %4 over the limit)")
                 .arg(QString::number(m_peers.size()), QString::number(maxConn), QString::number(openMine), QString::number(kPriorityOverCap / 4));
    else if (mine5s >= kOwn[int(who)].per5s) no = QStringLiteral("%1 of these started in the last 5 s").arg(mine5s);
    else if (asked && group5s >= 20) no = QStringLiteral("%1 callbacks asked by others started in the last 5 s").arg(group5s);
    else if (halfOpenMine >= kOwn[int(who)].halfOpen) no = QStringLiteral("%1 of these are still being made").arg(halfOpenMine);
    else if (halfOpenGroup >= (asked ? 8 : kPriorityHalfOpen)) no = QStringLiteral("%1 such connections are still being made").arg(halfOpenGroup);
    if (!no.isEmpty()) {
        if (why) *why = no;
        if (who != Asker::Own)
            logDropped(who, QStringLiteral("%1 to %2:%3 dropped: %4").arg(QString::fromLatin1(what), userText(ipToString(d.ip)), QString::number(d.port), no));
        return nullptr;
    }
    auto *conn = new Ed2kConnection();
    conn->setPolicySettings(m_cfg.s);   // [net-2] proxy / adapter
    auto *pc = new PeerConnection(this, conn, true, this);
    pc->setProperty("mxAllowObf", true);
    pc->setProperty("mxIp", d.ip);
    pc->setProperty("mxPort", d.port);
    pc->setProperty("mxHash", d.userHash);
    pc->setProperty("mxCrypt", d.cryptOptions);
    pc->setProperty("mxPriority", true);
    pc->setProperty("mxAsker", int(who));
    pc->setProperty("mxWhat", QString::fromLatin1(what));
    m_askerStarts[int(who)].append(now);
    ++m_askerStarted[int(who)];
    adoptPeer(pc);
    pc->startOutgoing(d, true);   // at once: not behind the source connects, not counted in their limits
    if (who != Asker::Own) log(QStringLiteral("%1: connecting to %2:%3").arg(QString::fromLatin1(what), userText(ipToString(d.ip)), QString::number(d.port)));
    return pc;
}

int Ed2kCore::callbackConnectsHalfOpen(Asker who) const
{
    int n = 0;
    for (const auto &p : std::as_const(m_peers))
        if (p && p->property("mxPriority").toBool() && !p->handshakeDone() && Asker(p->property("mxAsker").toInt()) == who) ++n;
    return n;
}

// [iss-11] N1 a refused callback is logged; within 10 s of that line the next ones of the same kind are counted
// and said in one line when the 10 s are over (a flood does not fill the log)
void Ed2kCore::logDropped(Asker who, const QString &line)
{
    DropLine &l = m_dropLines[int(who)];
    const qint64 now = nowMs();
    if (l.since >= 0 && now - l.since < 10000) {
        ++l.more;
        l.last = line;
        return;
    }
    if (l.more > 0) flushDropLines(false);
    l.since = now;
    l.more = 0;
    log(line);
    // [timers-615] coarse: a timer that comes early is started again below (a precise one held one of Windows'
    // few precise timers for 10 s)
    QTimer::singleShot(10000, Qt::CoarseTimer, this, [this] { flushDropLines(false); });
}

void Ed2kCore::flushDropLines(bool all)
{
    const qint64 now = nowMs();
    for (auto it = m_dropLines.begin(); it != m_dropLines.end(); ++it) {
        DropLine &l = it.value();
        if (l.more == 0) continue;
        if (!all && now - l.since < 10000) {   // a timer that came early: again when the 10 s are over
            QTimer::singleShot(int(10000 - (now - l.since)), Qt::CoarseTimer, this, [this] { flushDropLines(false); });
            continue;
        }
        log(QStringLiteral("%1 more like it in the last 10 s; the last: %2").arg(QString::number(l.more), l.last));
        l.more = 0;
        l.since = -1;
    }
}

// [iss-14] a connection asked for waits in this line while ed2k/maxHalfOpen attempts are open (they all sit in the
// table as "connecting"); the line had no timeout. Now a request has at most twice the connect timeout
// (connection/connectTimeoutSec, 25 s; eMule's CONNECTION_TIMEOUT is 40 s and eMule has no line), the line
// included: the attempt itself gets the connect timeout, or what is left of the two if that is less; one with
// less than kMinAttemptMs left is dropped without trying. So a peer that never answers leaves the table within
// twice the connect timeout (and the 2 s tick of the connection) on every platform, however many wait behind
// silent ones, and an attempt that waited a little still gets its full time when slots free up.
void Ed2kCore::startPendingConnects()
{
    const int maxHalfOpen = qBound(1, m_cfg.i(QStringLiteral("ed2k/maxHalfOpen"), 8), 100);
    const int maxPer5s = qBound(1, m_cfg.i(QStringLiteral("ed2k/maxConnectsPer5s"), 20), 200);
    const qint64 now = nowMs();
    const qint64 timeout = peerConnectTimeoutMs();
    const qint64 total = 2 * timeout;
    const qint64 minAttempt = qMin(kMinAttemptMs, timeout / 2);
    QList<QPointer<PeerConnection>> late;
    for (const auto &p : std::as_const(m_pendingConnects))
        if (p && now - p->property("mxAskedMs").toLongLong() > total - minAttempt) late << p;
    for (const QPointer<PeerConnection> &p : std::as_const(late)) {
        m_pendingConnects.removeAll(p);
        if (p) p->close(QStringLiteral("connect timeout: waited %1 s for one of the %2 connection attempts at once").arg((now - p->property("mxAskedMs").toLongLong()) / 1000).arg(maxHalfOpen));
    }
    int halfOpen = 0;
    for (const auto &p : m_peers)
        if (p && p->outgoing() && p->started() && !p->handshakeDone() && p->isOpen()) ++halfOpen;
    if (now - m_lastHalfOpenWindowMs > 5000) { m_lastHalfOpenWindowMs = now; m_connectsInWindow = 0; }
    while (!m_pendingConnects.isEmpty() && halfOpen < maxHalfOpen && m_connectsInWindow < maxPer5s) {
        QPointer<PeerConnection> pc = m_pendingConnects.takeFirst();
        if (!pc) continue;
        if (pc->conn()) pc->conn()->setConnectTimeoutMs(qBound(minAttempt, total - (now - pc->property("mxAskedMs").toLongLong()), timeout));
        PeerDescriptor d;
        d.ip = pc->property("mxIp").toUInt();
        d.port = quint16(pc->property("mxPort").toUInt());
        d.userHash = pc->property("mxHash").toByteArray();
        d.cryptOptions = quint8(pc->property("mxCrypt").toUInt());
        pc->startOutgoing(d, pc->property("mxAllowObf").toBool());
        ++halfOpen;
        ++m_connectsInWindow;
    }
}

// [share-ed2k] 4 a connection we make so that someone can download from us: a callback (server, direct, Kad buddy), or
// the slot of a queued client we connect back to
bool Ed2kCore::forUpload(const PeerConnection *pc)
{
    if (!pc->property("mxPriority").toBool()) return false;
    return Asker(pc->property("mxAsker").toInt()) != Asker::Own || pc->property("mxWhat").toString() == QLatin1String("upload slot");
}

void Ed2kCore::adoptPeer(PeerConnection *pc)
{
    m_peers.append(pc);
    connect(pc, &PeerConnection::handshakeComplete, this, &Ed2kCore::onPeerHandshake);
    connect(pc, &PeerConnection::closed, this, [this](PeerConnection *p, const QString &reason) {
        if (p->conn()) { m_closedIn += p->conn()->bytesIn(); m_closedOut += p->conn()->bytesOut(); }
        // [share-ed2k] 4 a connection made for someone's callback (or to a queued client whose slot came) that ended
        // before the hello: what became of it
        if (forUpload(p) && !p->handshakeDone()) {
            ++m_trace.callbackFailed;
            log(QStringLiteral("%1: connection failed before the hello: %2").arg(p->property("mxWhat").toString(), reason));
        }
        m_peers.removeAll(p);
        m_pendingConnects.removeAll(p);
        m_uploads->peerClosed(p);
        p->deleteLater();
        QMetaObject::invokeMethod(this, [this] { startPendingConnects(); }, Qt::QueuedConnection);
    });
}

void Ed2kCore::onNewConnection()
{
    while (m_listener->hasPendingConnections()) {
        QTcpSocket *s = m_listener->nextPendingConnection();
        const int maxConn = qBound(10, m_cfg.i(QStringLiteral("ed2k/maxConnections"), 100), 2000);
        if (!m_running || m_peers.size() >= maxConn + 20) { s->abort(); s->deleteLater(); continue; }
        auto *conn = new Ed2kConnection(s);
        // [net-2] obfuscation switched off means plain only, both ways (as eMule): an obfuscated
        // handshake is then not understood instead of being answered
        if (m_cryptSupported) conn->useIncomingDetection(m_userHash, m_cryptRequired);
        auto *pc = new PeerConnection(this, conn, false, this);
        adoptPeer(pc);
        pc->startIncoming();
    }
}

void Ed2kCore::onPeerHandshake(PeerConnection *pc)
{
    if (!pc->downloadSink()) {
        // a peer connected to us (slot offer, LowID callback answer) or we connected on a
        // callback request: give it to the source waiting for that peer
        for (const auto &s : std::as_const(m_sources)) {
            if (s && s->wantsConnection() && s->matchesIncoming(pc->info(), pc->ip())) {
                s->attach(pc);
                break;
            }
        }
    }
    // [share-ed2k] 4 the hello with a client that may download from us: one that connected to us, or one we called
    // back for a callback request
    if (forUpload(pc)) {
        ++m_trace.callbackConnected;
        ++m_trace.handshakes;
        log(QStringLiteral("%1: connection made, hello exchanged").arg(pc->property("mxWhat").toString()));
    } else if (!pc->outgoing()) {
        ++m_trace.handshakes;
        log(QStringLiteral("incoming client connection: hello exchanged (%1 this session)").arg(QString::number(m_trace.handshakes)));
    }
    m_uploads->peerConnected(pc);
    emit peerHandshake(pc);
}

void Ed2kCore::onCallbackRequested(quint32 ip, quint16 port, quint8 crypt, const QByteArray &uh)
{
    if (!acceptableSourceIp(ip)) return;
    PeerDescriptor d;
    d.ip = ip;
    d.port = port;
    d.cryptOptions = crypt;
    if (uh.size() == 16) d.userHash = uh;
    // [iss-11] H1 a LowID user can upload only through callbacks: never behind the source connects, never
    // dropped by the connection limit; if it cannot be made the log says why
    connectPeerNow(d, Asker::Server, "server callback request");   // logs what it did
}

void Ed2kCore::registerSource(Ed2kRangeSource *s) { m_sources.append(s); }
Ed2kRangeSource *Ed2kCore::sourceWaitingFor(const PeerConnection *pc) const
{
    for (const auto &s : std::as_const(m_sources))
        if (s && s->waitsFor(pc)) return s;
    return nullptr;
}
QList<Ed2kRangeSource *> Ed2kCore::sourcesWaitingForClientOf(const Ed2kRangeSource *holder) const
{
    QList<Ed2kRangeSource *> l;
    for (const auto &s : std::as_const(m_sources))
        if (s && s != holder && s->waitsForClientOf(holder->peer())) l << s;
    return l;
}

void Ed2kCore::unregisterSource(Ed2kRangeSource *s)
{
    for (int i = int(m_sources.size()) - 1; i >= 0; --i)
        if (!m_sources[i] || m_sources[i] == s) m_sources.removeAt(i);
}

// ---------------------------------------------------------------- re-ask registry
static QString askKey(const QString &peer, const QByteArray &file) { return peer + QLatin1Char('|') + toHex(file); }

qint64 Ed2kCore::msSinceAsk(const QString &peerKey, const QByteArray &fileHash) const
{
    auto it = m_askLog.constFind(askKey(peerKey, fileHash));
    if (it == m_askLog.cend()) return -1;
    return QDateTime::currentMSecsSinceEpoch() - it.value();
}
void Ed2kCore::noteAsk(const QString &peerKey, const QByteArray &fileHash)
{
    const QString key = askKey(peerKey, fileHash);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // an ask after the uploader's minimum time takes one early ask back (as eMule's own count does)
    if (auto e = m_early.find(key); e != m_early.end() && e->used > 0) {
        const qint64 last = m_askLog.value(key, 0);
        if (last > 0 && now - last >= MIN_REQUESTTIME_MS) --e->used;
    }
    m_askLog.insert(key, now);
}
void Ed2kCore::noteUserStop(const QString &peerKey, const QByteArray &fileHash)
{
    EarlyAsk &e = m_early[askKey(peerKey, fileHash)];
    e.stopped = true;
    e.lastMs = QDateTime::currentMSecsSinceEpoch();
}
bool Ed2kCore::takeEarlyAsk(const QString &peerKey, const QByteArray &fileHash)
{
    const QString key = askKey(peerKey, fileHash);
    auto e = m_early.find(key);
    if (e == m_early.end() || !e->stopped) return false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 last = m_askLog.value(key, 0);
    if (last > 0 && now - last < MIN_REQUESTTIME_MS) {   // the uploader will count this one
        if (e->used >= EARLY_ASKS_MAX) return false;     // (the stop stays noted: the regular time applies)
        ++e->used;
    }
    e->stopped = false;
    e->lastMs = now;
    return true;
}
// [share-ed2k] round 2 a client is asked for sources the way eMule and aMule ask (IsSourceRequestAllowed): the times
// count per client, whatever the file, since the client answers once per its own times and ignores what comes
// earlier (OP_REQUESTSOURCES: SetLastSrcReqTime per client; 40 minutes for a rare part file, 160 otherwise). Asked
// per client and file, a client we download three files from was asked three times and answered once.
// A rare file (at most 10 sources) may ask a client again after 40 minutes; one with at most 50 sources too, when no
// client was asked for it in the last 5 minutes; any file after 160 minutes and 20 minutes. A complete source is asked
// only by the last rule.
bool Ed2kCore::sourceExchangeAllowed(const QString &peerKey, const QByteArray &fileHash, bool peerComplete)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch() + kSxLatencyMs;
    const qint64 lastClient = m_sxLog.value(peerKey, 0);
    const bool never = lastClient == 0;
    const qint64 passedClient = now - lastClient;
    const qint64 passedFile = now - m_sxFileLog.value(fileHash, 0);
    int sources = 0;
    for (const DownloadCtx *d : downloadsByHash(fileHash)) sources = qMax(sources, int(d->knownSources.size()));
    const bool clientRare = !peerComplete && (never || passedClient > kSxReaskMs);
    if (clientRare && sources <= kSxRareFile / 5) return true;
    if (clientRare && sources <= kSxRareFile && passedFile > kSxFileMs) return true;
    return (never || passedClient > kSxCommonMs) && passedFile > 4 * kSxFileMs;
}
void Ed2kCore::noteSourceExchange(const QString &peerKey, const QByteArray &fileHash)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    m_sxLog.insert(peerKey, now);
    m_sxFileLog.insert(fileHash, now);
}

void Ed2kCore::loadState()
{
    QFile f(QDir(m_dataDir).filePath(QStringLiteral("state.json")));
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject o = QJsonDocument::fromJson(f.read(4 * 1024 * 1024)).object();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QJsonObject asks = o.value(QStringLiteral("asks")).toObject();
    for (auto it = asks.begin(); it != asks.end(); ++it) {
        const qint64 t = qint64(it.value().toDouble());
        if (now - t < 2LL * 3600 * 1000) m_askLog.insert(it.key(), t);
    }
    const QJsonObject early = o.value(QStringLiteral("early")).toObject();
    for (auto it = early.begin(); it != early.end(); ++it) {
        const QJsonObject x = it.value().toObject();
        EarlyAsk e;
        e.stopped = x.value(QStringLiteral("stopped")).toBool();
        e.used = qBound(0, x.value(QStringLiteral("used")).toInt(), EARLY_ASKS_MAX);
        e.lastMs = qint64(x.value(QStringLiteral("t")).toDouble());
        if (now - e.lastMs < kEarlyKeepMs && (e.stopped || e.used > 0)) m_early.insert(it.key(), e);
    }
    const QJsonObject sx = o.value(QStringLiteral("sx")).toObject();
    for (auto it = sx.begin(); it != sx.end(); ++it) {
        const qint64 t = qint64(it.value().toDouble());
        // [share-ed2k] round 2 by client; a state of before was by client and file ("peer|hash"): the latest per client
        const QString peer = it.key().section(QLatin1Char('|'), 0, 0);
        if (now - t < kSxCommonMs && t > m_sxLog.value(peer, 0)) m_sxLog.insert(peer, t);
    }
}

QList<mx::MemoryUse> Ed2kCore::memoryUse() const
{
    qint64 known = 0;
    for (const DownloadCtx &d : m_downloads) known += d.knownSources.size();
    const qint64 asks = m_askLog.size() + m_sxLog.size() + m_sxFileLog.size() + m_early.size();
    // estimates: a connection with its buffers ~48 KB, a source ~2 KB, a remembered ask ~200 bytes
    return {{QStringLiteral("eD2k connections"), qint64(m_peers.size()), qint64(m_peers.size()) * 48 * 1024},
            {QStringLiteral("eD2k sources"), qint64(m_sources.size()), qint64(m_sources.size()) * 2048},
            {QStringLiteral("eD2k sources known"), known, known * 100},
            {QStringLiteral("eD2k asks remembered"), asks, asks * 200},
            {QStringLiteral("eD2k shared files"), qint64(m_shared.size()), qint64(m_shared.size()) * 700}};
}

void Ed2kCore::saveState()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QJsonObject asks, sx;
    // [iss-11] what is too old to be saved goes from memory too: one entry per peer and file asked,
    // a long run with many downloads and sources gathered them without end
    for (auto it = m_askLog.begin(); it != m_askLog.end();) {
        if (now - it.value() >= 2LL * 3600 * 1000) { it = m_askLog.erase(it); continue; }
        asks.insert(it.key(), double(it.value()));
        ++it;
    }
    for (auto it = m_sxLog.begin(); it != m_sxLog.end();) {
        if (now - it.value() >= kSxCommonMs) { it = m_sxLog.erase(it); continue; }
        sx.insert(it.key(), double(it.value()));
        ++it;
    }
    for (auto it = m_sxFileLog.begin(); it != m_sxFileLog.end();)   // not kept over a restart
        it = now - it.value() >= 4 * kSxFileMs ? m_sxFileLog.erase(it) : std::next(it);
    QJsonObject early;
    for (auto it = m_early.begin(); it != m_early.end();) {
        if (now - it->lastMs >= kEarlyKeepMs || (!it->stopped && it->used <= 0)) { it = m_early.erase(it); continue; }
        QJsonObject x;
        x.insert(QStringLiteral("stopped"), it->stopped);
        x.insert(QStringLiteral("used"), it->used);
        x.insert(QStringLiteral("t"), double(it->lastMs));
        early.insert(it.key(), x);
        ++it;
    }
    QJsonObject o;
    o.insert(QStringLiteral("asks"), asks);
    o.insert(QStringLiteral("early"), early);
    o.insert(QStringLiteral("sx"), sx);
    QDir().mkpath(m_dataDir);
    QSaveFile f(QDir(m_dataDir).filePath(QStringLiteral("state.json")));
    if (f.open(QIODevice::WriteOnly)) { f.write(QJsonDocument(o).toJson(QJsonDocument::Compact)); f.commit(); }
}

// ---------------------------------------------------------------- downloads
DownloadCtx *Ed2kCore::ensureDownload(const QString &id, const mx::FileHashes &h, qint64 size, const QString &name)
{
    auto it = m_downloads.find(id);
    if (it == m_downloads.end()) {
        DownloadCtx d;
        d.id = id;
        d.hashes = h;
        d.size = size;
        d.name = name;
        if (h.aich.size() == 20) {   // [aich-615] the download's own root: trusted at once
            d.ownAich = h.aich;
            d.aichKnown = true;
        }
        it = m_downloads.insert(id, d);
        if (h.ed2k.size() == 16 && size > 0 && size < PARTSIZE) {
            // one-part file: the file hash is the only part hash
            it->hashsetKnown = true;
            const QString did = id;
            const QByteArray fh = h.ed2k;
            QMetaObject::invokeMethod(this, [this, did, fh] {
                emit hashSetLearned(did, QStringLiteral("ed2k-parts"), PARTSIZE, {fh});
            }, Qt::QueuedConnection);
        }
    } else {
        it->hashes.mergeFrom(h);
        if (h.aich.size() == 20 && it->ownAich.isEmpty()) {
            // [aich-615] a root the download comes with now wins over one the sources agreed on before
            it->ownAich = h.aich;
            if (it->hashes.aich != h.aich) {
                if (!it->aichConflictLogged)
                    log(QStringLiteral("AICH root for %1: the sources agreed on another one than the download has; the download's stays")
                            .arg(it->name.isEmpty() ? toHex(h.ed2k) : userText(it->name)));
                it->aichConflictLogged = true;
                it->hashes.aich = h.aich;
            }
            it->aichKnown = true;
            it->aichVotes.clear();
        }
        if (size > 0) it->size = size;
        if (!name.isEmpty()) it->name = name;
    }
    return &it.value();
}

DownloadCtx *Ed2kCore::download(const QString &id)
{
    auto it = m_downloads.find(id);
    return it == m_downloads.end() ? nullptr : &it.value();
}

QList<DownloadCtx *> Ed2kCore::downloadsByHash(const QByteArray &ed2k)
{
    QList<DownloadCtx *> out;
    for (auto it = m_downloads.begin(); it != m_downloads.end(); ++it)
        if (it->hashes.ed2k == ed2k) out.append(&it.value());
    return out;
}

bool Ed2kCore::hashsetKnown(const QByteArray &fileHash) const
{
    for (const DownloadCtx &d : m_downloads)
        if (d.hashes.ed2k == fileHash && d.hashsetKnown) return true;
    return false;
}

void Ed2kCore::findSources(const QString &id, const mx::FileHashes &h, qint64 size, const QString &name)
{
    if (h.ed2k.size() != 16 || size <= 0) return;
    DownloadCtx *d = ensureDownload(id, h, size, name);
    d->findingSources = true;
    d->nextServerAskMs = 0;
    QMetaObject::invokeMethod(this, [this] { tick(); }, Qt::QueuedConnection);
}

void Ed2kCore::stopFindSources(const QString &id)
{
    if (DownloadCtx *d = download(id)) d->findingSources = false;
}

void Ed2kCore::learnHashset(const QByteArray &fileHash, const QList<QByteArray> &parts)
{
    for (DownloadCtx *d : downloadsByHash(fileHash)) {
        if (d->partHashes.isEmpty()) d->partHashes = parts;
        if (d->hashsetKnown) continue;
        d->hashsetKnown = true;
        log(QStringLiteral("hashset for %1 verified (%2 part hashes)").arg(d->name.isEmpty() ? toHex(fileHash) : userText(d->name), QString::number(parts.size())));
        emit hashSetLearned(d->id, QStringLiteral("ed2k-parts"), PARTSIZE, parts);
    }
}

// [aich-615] eMule 0.50a's counting (SHAHashSet.cpp UntrustedHashReceived, CAICHUntrustedHash::AddSigningIP): the
// sources are counted by their /20 network (ip & 0x00F0FFFF in eD2k order, the first 20 bits of the address); a root
// is trusted when at least kAichMinSources networks sent it and they are at least kAichMinPercent percent (rounded
// down) of all the networks counted for any root; a network that sent one root cannot bring a new one. The root the
// download came with is trusted already and stays: a source that differs is logged once.
// Where it differs from eMule (stricter, bounded): eMule keeps counting after AICH_TRUSTED and moves to a new majority;
// here the votes are dropped once a root is trusted and nothing is counted any more (the engine has taken the root as
// trusted by then). eMule keeps every vote; here at most kAichMaxRoots roots and kAichMaxVotes networks per download,
// what comes beyond is not counted.
void Ed2kCore::learnAich(const QByteArray &fileHash, const QByteArray &aich, quint32 fromIp)
{
    if (aich.size() != 20 || fromIp == 0) return;
    const quint32 net = fromIp & 0x00F0FFFFu;
    for (DownloadCtx *d : downloadsByHash(fileHash)) {
        if (!d->ownAich.isEmpty()) {
            if (aich != d->ownAich && !d->aichConflictLogged) {
                d->aichConflictLogged = true;
                log(QStringLiteral("AICH root for %1: a source sent another one than the download has; the download's stays")
                        .arg(d->name.isEmpty() ? toHex(fileHash) : userText(d->name)));
            }
            continue;
        }
        if (d->aichKnown) continue;
        qsizetype total = 0;
        for (const QSet<quint32> &s : std::as_const(d->aichVotes)) total += s.size();
        if (total >= kAichMaxVotes) continue;
        auto it = d->aichVotes.find(aich);
        if (it == d->aichVotes.end()) {
            bool votedOther = false;
            for (const QSet<quint32> &s : std::as_const(d->aichVotes)) votedOther = votedOther || s.contains(net);
            if (votedOther || d->aichVotes.size() >= kAichMaxRoots) continue;
            it = d->aichVotes.insert(aich, {});
        }
        if (it->contains(net)) continue;
        it->insert(net);
        ++total;
        QByteArray best;
        qsizetype bestVotes = 0;
        for (auto v = d->aichVotes.cbegin(); v != d->aichVotes.cend(); ++v)
            if (v->size() > bestVotes) { bestVotes = v->size(); best = v.key(); }
        if (bestVotes < kAichMinSources || 100 * bestVotes / total < kAichMinPercent) continue;
        log(QStringLiteral("AICH root for %1 trusted: %2 of %3 source networks agree")
                .arg(d->name.isEmpty() ? toHex(fileHash) : userText(d->name), QString::number(bestVotes), QString::number(total)));
        d->aichKnown = true;
        d->aichVotes.clear();
        mx::FileHashes more;
        more.aich = best;
        d->hashes.aich = best;
        emit hashesLearned(d->id, more);
    }
}

void Ed2kCore::addSources(const QByteArray &fileHash, const QList<PeerDescriptor> &list, const QString &origin, mx::Net net)
{
    const QList<DownloadCtx *> dls = downloadsByHash(fileHash);
    if (dls.isEmpty()) return;
    const bool weLow = lowId();
    int self = 0;
    for (DownloadCtx *d : dls) {
        QList<mx::SearchSource> out;
        for (PeerDescriptor p : list) {
            if (!p.isValid()) continue;
            if (isSelfPeer(p)) { ++self; continue; }   // [share-ed2k] round 2 never a source that is ourselves
            if (p.needsKadCallback()) {
                if (!canAcceptIncoming() || p.userHash.size() != 16) continue;   // they must connect to us
            } else if (p.isLowId()) {
                if (weLow || !p.serverIp) continue;   // LowID↔LowID cannot connect
            } else {
                if (!acceptableSourceIp(p.ip) || isOwnAddress(p.ip, p.port)) continue;
            }
            p.fileHash = fileHash;
            const QString key = p.key();
            if (d->knownSources.contains(key)) continue;
            if (d->knownSources.size() >= qBound(10, m_cfg.i(QStringLiteral("ed2k/maxSourcesPerFile"), 400), 5000)) break;
            d->knownSources.insert(key);
            mx::SearchSource s;
            s.net = net;
            s.uri = formatPeerUri(p);
            s.connection = net == mx::Net::Kad ? QStringLiteral("Kad") : QStringLiteral("eD2k");
            s.user.net = net;
            s.user.id = p.userHash.size() == 16 ? toHex(p.userHash) : key;
            s.user.name = key;
            if (!p.isLowId() && p.ip) s.user.address = QStringLiteral("%1:%2").arg(ipToString(p.ip)).arg(p.port);
            s.extra.insert(QStringLiteral("origin"), origin);
            if (p.isLowId() || p.needsKadCallback()) s.extra.insert(QStringLiteral("lowId"), true);
            out.append(s);
        }
        if (!out.isEmpty()) {
            log(QStringLiteral("%1 new source(s) via %2 for %3").arg(out.size()).arg(origin, d->name.isEmpty() ? toHex(fileHash) : userText(d->name)));
            emit sourcesFound(d->id, out);
        }
    }
    if (self) log(QStringLiteral("%1 source(s) via %2 skipped: this program itself").arg(QString::number(self), origin));
}

// ---------------------------------------------------------------- shared files
void Ed2kCore::setSharedFiles(const QList<mx::SharedFile> &files)
{
    m_shared.clear();
    for (const mx::SharedFile &f : files)
        if (f.hashes.ed2k.size() == 16 && f.size > 0) m_shared.insert(f.hashes.ed2k, f);
    if (m_servers) m_servers->publishFiles(m_shared.values());
    if (m_uploads) m_uploads->sharedFilesChanged();   // [net-3] nothing more of a file that left the shares
}

bool Ed2kCore::sharedFile(const QByteArray &ed2k, mx::SharedFile *out) const
{
    auto it = m_shared.constFind(ed2k);
    if (it != m_shared.cend()) { if (out) *out = it.value(); return true; }
    if (m_ctx.library) {
        mx::FileHashes h;
        h.ed2k = ed2k;
        mx::SharedFile f;
        if (m_ctx.library->findByHash(h, &f) && f.hashes.ed2k == ed2k) { if (out) *out = f; return true; }
    }
    return false;
}

bool Ed2kCore::isPartialFile(const QByteArray &ed2k) const
{
    if (m_shared.contains(ed2k)) return false;
    for (const DownloadCtx &d : m_downloads) if (d.hashes.ed2k == ed2k) return true;
    // [up-1] any running download the engine serves (a torrent with a known ed2k hash, too)
    if (m_ctx.library) {
        mx::FileHashes h;
        h.ed2k = ed2k;
        if (m_ctx.library->partialRanges(h, nullptr)) return true;
    }
    return false;
}

QList<bool> Ed2kCore::availableParts(const QByteArray &ed2k, qint64 size)
{
    const int n = dataPartCount(size);
    if (!isPartialFile(ed2k) || !m_ctx.library || n <= 0 || n > 30000) return {};
    mx::FileHashes h;
    h.ed2k = ed2k;
    // [share-ed2k] the engine says which byte ranges are verified: exact and at once (no 30 s cache)
    QList<QPair<qint64, qint64>> have;
    if (m_ctx.library->partialRanges(h, &have)) return partsFromRanges(have, size);
    PartCache &c = m_partCache[ed2k];
    if (c.atMs >= 0 && nowMs() - c.atMs < 30000 && c.parts.size() == n) return c.parts;
    c.parts.clear();
    for (int i = 0; i < n; ++i) {
        // the library only returns verified data; parts are verified as a whole
        const qint64 a = qint64(i) * PARTSIZE, b = qMin(size, a + PARTSIZE) - 1;
        c.parts.append(!m_ctx.library->read(h, a, 1).isEmpty() && !m_ctx.library->read(h, b, 1).isEmpty());
    }
    c.atMs = nowMs();
    if (m_partCache.size() > 64) m_partCache.clear();
    return c.parts;
}

// [share-ed2k] the eD2k parts that lie wholly inside the verified ranges [first, second)
QList<bool> Ed2kCore::partsFromRanges(QList<QPair<qint64, qint64>> ranges, qint64 size)
{
    const int n = dataPartCount(size);
    if (n <= 0 || n > 30000) return {};
    std::sort(ranges.begin(), ranges.end());
    QList<QPair<qint64, qint64>> merged;
    for (const auto &r : std::as_const(ranges)) {
        if (r.second <= r.first) continue;
        if (!merged.isEmpty() && r.first <= merged.last().second) merged.last().second = qMax(merged.last().second, r.second);
        else merged.append(r);
    }
    QList<bool> parts(n, false);
    qsizetype k = 0;
    for (int i = 0; i < n; ++i) {
        const qint64 a = qint64(i) * PARTSIZE, b = qMin(size, a + PARTSIZE);
        while (k < merged.size() && merged[k].second <= a) ++k;
        parts[i] = k < merged.size() && merged[k].first <= a && merged[k].second >= b;
    }
    return parts;
}

QByteArray Ed2kCore::partStatus(const QByteArray &ed2k, qint64 size, bool zeroWhenNone)
{
    const QList<bool> parts = availableParts(ed2k, size);
    Writer w;
    // [share-ed2k] 1d <0> says "nothing" in a request's extended info, but "a complete file" in OP_FILESTATUS and
    // OP_REASKACK (eMule ProcessFileStatus: a part count of 0 sets every part): there a file still downloading
    // without a verified part is the full count and no bit
    if (zeroWhenNone && !parts.contains(true)) { w.u16(0); return w.take(); }
    const int count = ed2kPartCount(size);
    w.u16(quint16(count));
    QByteArray bits((count + 7) / 8, '\0');
    for (int i = 0; i < parts.size() && i < count; ++i) if (parts[i]) bits[i / 8] = char(quint8(bits[i / 8]) | (1u << (i % 8)));
    w.bytes(bits);
    return w.take();
}

// [share-ed2k] 1a the running downloads a server may list as ours: served by the library (verified data, sharing of
// incomplete files on), one whole eD2k part verified, and a hashset request for it can be answered (eMule adds a part
// file to its shared list when the first part completes and the hashset is known: SafeAddKFile)
QList<mx::SharedFile> Ed2kCore::servedPartials() const
{
    QList<mx::SharedFile> out;
    if (!m_ctx.library) return out;
    QSet<QByteArray> seen;
    for (const DownloadCtx &d : m_downloads) {
        const QByteArray &e = d.hashes.ed2k;
        if (e.size() != 16 || seen.contains(e) || m_shared.contains(e)) continue;
        seen.insert(e);
        mx::FileHashes h;
        h.ed2k = e;
        QList<QPair<qint64, qint64>> have;
        mx::SharedFile f;
        if (!m_ctx.library->partialRanges(h, &have) || !m_ctx.library->findByHash(h, &f) || f.hashes.ed2k != e) continue;
        if (f.size <= 0) f.size = d.size;
        if (f.size <= 0 || !partsFromRanges(have, f.size).contains(true)) continue;
        if (f.size >= PARTSIZE && m_ctx.library->ed2kPartHashes(h).isEmpty() && d.partHashes.isEmpty()) continue;
        if (f.name.isEmpty()) f.name = d.name;
        if (f.name.isEmpty()) continue;   // a server needs a name
        out.append(f);
    }
    // [share-ed2k] round 2 and the downloads we have no context for: restored paused or queued (the engine opened
    // their part files), never started on eD2k this run. Only a trusted hashset makes them offerable here.
    for (const mx::SharedFile &p : m_ctx.library->partialShares()) {
        const QByteArray &e = p.hashes.ed2k;
        if (e.size() != 16 || seen.contains(e) || m_shared.contains(e) || p.size <= 0 || p.name.isEmpty()) continue;
        seen.insert(e);
        QList<QPair<qint64, qint64>> have;
        if (!m_ctx.library->partialRanges(p.hashes, &have) || !partsFromRanges(have, p.size).contains(true)) continue;
        if (p.size >= PARTSIZE && m_ctx.library->ed2kPartHashes(p.hashes).isEmpty()) continue;
        out.append(p);
    }
    return out;
}

QList<QByteArray> Ed2kCore::downloadPartHashes(const QByteArray &ed2k) const
{
    for (const DownloadCtx &d : m_downloads) if (d.hashes.ed2k == ed2k && !d.partHashes.isEmpty()) return d.partHashes;
    return {};
}

// ---------------------------------------------------------------- periodic
void Ed2kCore::tick()
{
    if (!m_running) return;
    startPendingConnects();
    const qint64 now = nowMs();
    for (DownloadCtx &d : m_downloads) {
        if (!d.findingSources) continue;
        if (now >= d.nextServerAskMs && m_servers->current()) {
            m_servers->requestSources(d.hashes.ed2k, d.size, d.nextServerAskMs == 0);
            d.nextServerAskMs = now + SERVERREASKTIME_MS;
        }
    }
    // transfer rates over all peer connections
    qint64 in = m_closedIn, out = m_closedOut;
    for (const auto &p : m_peers) if (p && p->conn()) { in += p->conn()->bytesIn(); out += p->conn()->bytesOut(); }
    m_rateDown = int(qMax<qint64>(0, in - m_prevIn));
    m_rateUp = int(qMax<qint64>(0, out - m_prevOut));
    m_prevIn = in;
    m_prevOut = out;
    ++m_tickCount;
    if (m_tickCount % 5 == 0) emit statusChanged();
    if (m_tickCount % 5 == 0 && m_servers) {   // [share-ed2k] 1a the running downloads a server may list
        const QList<mx::SharedFile> partials = servedPartials();
        QList<QByteArray> keys;
        for (const mx::SharedFile &f : partials) keys.append(f.hashes.ed2k);
        if (keys != m_servedPartialKeys) {
            m_servedPartialKeys = keys;
            m_servers->setPartialFiles(partials);
        }
    }
    if (m_tickCount % 300 == 0) saveState();
}


// [enc-1] how many open (handshaked) peer connections are obfuscated
void Ed2kCore::obfuscationCounts(int *obfuscated, int *all) const
{
    int o = 0, a = 0;
    for (const QPointer<PeerConnection> &p : m_peers) {
        if (!p || !p->isOpen() || !p->handshakeDone()) continue;
        ++a;
        if (p->obfuscated()) ++o;
    }
    if (obfuscated) *obfuscated = o;
    if (all) *all = a;
}

} // namespace mx::ed2k

// SPDX-License-Identifier: GPL-3.0-or-later
// Gnutella plugin: incoming connections, answering queries, uploads, PUSH, THEX cache.
#include "gnut_plugin_impl.h"
#include "gnut_huge.h"

#include "mx/log_text.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"
#include "mxhash/encoding.h"
#include "mxhash/tiger_tree.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QRunnable>
#include <QtCore/QThreadPool>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkInterface>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

#include <algorithm>

namespace mx::gnut {

static constexpr int kMaxSniffing = 64;
static constexpr int kMaxSessions = 200;
static constexpr int kQueueMax = 32;

// ---------------------------------------------------------------- reachability
bool GnutellaPlugin::firewalled() const
{
    const QString mode = setting(QString(keys::connection::Firewalled), QStringLiteral("auto")).toString();
    if (!setting(QString(keys::connection::AcceptIncoming), true).toBool()) return true;
    if (mode == QLatin1String("open")) return false;
    if (mode == QLatin1String("firewalled")) return true;
    return !m_reachable;
}

HostPort GnutellaPlugin::selfAddress() const
{
    HostPort h;
    h.ip = m_externalIp;
    h.port = m_port;
    return h;
}

bool GnutellaPlugin::isSelf(const HostPort &a, const QByteArray &guid) const
{
    if (guid.size() == 16 && guid == m_guid) return true;
    if (!a.isValid() || !m_port) return false;
    if (a.port != m_port && !m_mappedPorts.contains(a.port)) return false;
    if (a.ip == m_externalIp || (a.ip >> 24) == 127) return true;
    if (!m_localIpsAge.isValid() || m_localIpsAge.elapsed() > 60000) {   // an adapter can come and go
        m_localIps.clear();
        for (const QHostAddress &h : QNetworkInterface::allAddresses()) {
            bool ok = false;
            const quint32 v4 = h.toIPv4Address(&ok);
            if (ok) m_localIps.insert(v4);
        }
        m_localIpsAge.start();
    }
    return m_localIps.contains(a.ip);
}

void GnutellaPlugin::portMappingChanged(const mx::PortMapping &m)
{
    if (m.proto != QLatin1String("TCP") || m.internalPort != m_port) return;
    if (m.result == mx::PortMapping::Mapped && m.externalPort > 0) m_mappedPorts.insert(quint16(m.externalPort));
    else m_mappedPorts.clear();
}

void GnutellaPlugin::noteReachable(quint32 peerIp, const QString &how)
{
    // a connection from the outside proves we are reachable; a private peer only counts when our
    // ultrapeers are private too (LAN / loopback tests)
    bool privateUps = false;
    for (UltrapeerConnection *c : m_conns) if (!isRoutableIp(c->address().ip)) privateUps = true;
    if (!isRoutableIp(peerIp) && !privateUps) return;
    m_evidence.start();            // [share-gnut] fresh evidence, also while reachable already
    m_reachCheck.invalidate();
    if (m_reachable) return;
    m_reachable = true;
    m_reachableHow = how;
    m_browseCache.clear();
    log(QStringLiteral("incoming connection (%1) from %2: not firewalled").arg(how, userText(ipToString(peerIp))));
    emitStatus();
}

// [share-gnut] the evidence of being reachable is gone (checkReachability)
void GnutellaPlugin::noteFirewalledAgain(const QString &why)
{
    if (!m_reachable) return;
    m_reachable = false;
    m_reachableHow.clear();
    ++m_stats.reachableLost;
    m_browseCache.clear();         // our hits say "firewalled" now
    log(QStringLiteral("firewalled again: %1; uploads need PUSH now").arg(why));
    emitStatus();
    askPushProxies(true);
}

int GnutellaPlugin::pushProxyCount() const
{
    int n = 0;
    for (UltrapeerConnection *c : connectedUps()) if (c->pushProxyAddr.isValid()) ++n;
    return n;
}

void GnutellaPlugin::onNewConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QTcpSocket *s = m_server->nextPendingConnection();
        if (!s) break;
        if (m_sniff.size() + m_tlsHandshaking.size() >= kMaxSniffing || m_sessions.size() >= kMaxSessions ||
            !setting(QString(keys::connection::AcceptIncoming), true).toBool()) {
            s->abort();
            s->deleteLater();
            continue;
        }
        s->setParent(this);
        beginSniff(s);
    }
}

void GnutellaPlugin::beginSniff(QTcpSocket *s)
{
    {
        m_sniff.insert(s, QByteArray());
        connect(s, &QTcpSocket::readyRead, this, [this, s] { onSniffReadyRead(s); });
        connect(s, &QTcpSocket::disconnected, this, [this, s] {
            if (!m_sniff.contains(s)) return;
            // connect-back probes sometimes close right after "\n\n"
            const QByteArray b = m_sniff.take(s);
            if (b.trimmed().isEmpty() || b.startsWith("CONNECT BACK")) {
                ++m_stats.connectBacks;
                noteReachable(s->peerAddress().toIPv4Address(), MX_TR("TCP connect-back"));
            }
            s->deleteLater();
        });
        QTimer::singleShot(20000, s, [this, s] {
            if (m_sniff.remove(s)) { s->abort(); s->deleteLater(); }
        });
    }
}

// [enc-1] an incoming TLS ClientHello: finish the handshake, then sniff the decrypted stream
void GnutellaPlugin::onTlsIncoming(QTcpSocket *s, const QByteArray &first)
{
    m_sniff.remove(s);
    s->disconnect(this);
    auto *t = new TlsSocket(m_tls, TlsSocket::TlsOnly, this);
    m_tlsHandshaking.insert(t);
    connect(t, &TlsSocket::encrypted, this, [this, t] {
        if (!m_tlsHandshaking.remove(t)) return;
        t->disconnect(this);
        qCDebug(lcGnut).noquote() << "incoming TLS from" << userText(t->peerAddress().toString()) << t->cipherName();
        beginSniff(t);
        if (t->bytesAvailable() > 0) onSniffReadyRead(t);
    });
    connect(t, &QTcpSocket::errorOccurred, this, [this, t](QAbstractSocket::SocketError) {
        if (!m_tlsHandshaking.remove(t)) return;
        qCDebug(lcGnut).noquote() << "incoming TLS from" << userText(t->peerAddress().toString()) << "failed:" << t->tlsError();
        t->disconnect(this);
        t->deleteLater();
    });
    t->startServer(s, first);
}

void GnutellaPlugin::onSniffReadyRead(QTcpSocket *s)
{
    auto it = m_sniff.find(s);
    if (it == m_sniff.end()) return;
    const QByteArray in = s->read(8192 - it->size());
    if (m_ctx.limiter) m_ctx.limiter->accountExempt(mx::RateLimiter::Down, mx::Net::Gnutella, in.size(), 0);   // [glue-3] [bw-2] first bytes of a connection (handshake or request): not charged
    // [enc-1] TLS on the same port: a ClientHello as the very first bytes
    const bool overTls = qobject_cast<TlsSocket *>(s) != nullptr;
    if (it->isEmpty() && !overTls && looksLikeTlsClientHello(in)) {
        if (tlsMode() == TlsMode::Off || !ensureTls()) {
            if (m_tls) ++m_tls->stats.inRefused;
            m_sniff.remove(s); s->disconnect(this); s->abort(); s->deleteLater();
            return;
        }
        noteReachable(s->peerAddress().toIPv4Address(), QStringLiteral("TLS"));
        onTlsIncoming(s, in);
        return;
    }
    it->append(in);
    const QByteArray b = *it;           // copy: the map entry is removed below
    const quint32 peerIp = s->peerAddress().toIPv4Address();
    const auto dropSock = [this, s] { m_sniff.remove(s); s->disconnect(this); s->abort(); s->deleteLater(); };
    if (!overTls && tlsMode() == TlsMode::Require &&
        (b.startsWith("GNUTELLA") || b.startsWith("GET ") || b.startsWith("HEAD ") || b.startsWith("GIV "))) {
        if (m_tls) ++m_tls->stats.inRefused;
        noteReachable(peerIp, MX_TR("plain, refused"));
        dropSock();                                    // [enc-1] Require encryption: no plain connections
        return;
    }
    if (b.startsWith("GNUTELLA CONNECT/")) {
        HeaderReader r(8192, 100, 4096);
        r.feed(b);
        if (r.error()) { dropSock(); return; }
        if (!r.complete()) { if (b.size() >= 8192) dropSock(); return; }
        m_sniff.remove(s);
        s->disconnect(this);
        noteReachable(peerIp, MX_TR("Gnutella handshake"));
        answerIncomingHandshake(s, r.block());
        return;
    }
    if (b.startsWith("GET ") || b.startsWith("HEAD ")) {
        m_sniff.remove(s);
        s->disconnect(this);
        noteReachable(peerIp, QStringLiteral("HTTP"));
        auto *u = new UploadSession(this, s, b, false, this);
        m_sessions.insert(u);
        connect(u, &UploadSession::finished, this, [this, u] { m_sessions.remove(u); });
        return;
    }
    if (b.startsWith("GIV ")) {
        const int end = int(b.indexOf("\n\n")) >= 0 ? int(b.indexOf("\n\n")) : int(b.indexOf("\r\n\r\n"));
        if (end < 0) { if (b.size() > 2048) dropSock(); return; }
        m_sniff.remove(s);
        s->disconnect(this);
        noteReachable(peerIp, QStringLiteral("GIV"));
        handleGiv(s, b.left(end));
        return;
    }
    if (b.startsWith("CONNECT BACK") || b.startsWith("\n") || b.startsWith("\r\n")) {
        ++m_stats.connectBacks;
        noteReachable(peerIp, MX_TR("TCP connect-back"));
        dropSock();
        return;
    }
    if (b.size() >= 16 && !b.startsWith("GNUTELLA") && !b.startsWith("GE") && !b.startsWith("HE") && !b.startsWith("GI")) {
        dropSock();
    }
}

void GnutellaPlugin::answerIncomingHandshake(QTcpSocket *s, const HeaderBlock &h)
{
    ++m_stats.incomingHandshakes;
    const QString agent = h.first(QStringLiteral("User-Agent")).left(80);
    if (m_stats.incomingAgents.size() < 50) m_stats.incomingAgents << agent;
    HeaderBlock r;
    r.firstLine = QStringLiteral("GNUTELLA/0.6 503 I am a leaf");
    r.add(QStringLiteral("User-Agent"), m_userAgent);
    r.add(QStringLiteral("X-Ultrapeer"), QStringLiteral("False"));
    r.add(QStringLiteral("Remote-IP"), s->peerAddress().toString());
    QStringList ups;
    for (UltrapeerConnection *c : connectedUps()) if (isRoutableIp(c->address().ip)) ups << c->id();
    for (const HostPort &g : m_hosts.goodHosts(10)) if (!ups.contains(g.toString()) && ups.size() < 10) ups << g.toString();
    if (!ups.isEmpty()) r.add(QStringLiteral("X-Try-Ultrapeers"), ups.join(QLatin1Char(',')));
    s->write(r.serialize());
    log(QStringLiteral("answered incoming handshake from %1 (%2) with 503 + %3 ultrapeers").arg(userText(s->peerAddress().toString()), userText(agent)).arg(ups.size()));
    connect(s, &QTcpSocket::bytesWritten, s, [s] { if (s->bytesToWrite() == 0) s->disconnectFromHost(); });
    connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
    QTimer::singleShot(5000, s, [s] { s->abort(); s->deleteLater(); });
}

void GnutellaPlugin::handleGiv(QTcpSocket *s, const QByteArray &lineIn)
{
    ++m_stats.givsReceived;
    // "GIV <index>:<servent guid hex>/<file name>"
    const QByteArray line = lineIn.trimmed().mid(4);
    const int colon = int(line.indexOf(':'));
    const int slash = int(line.indexOf('/', colon + 1));
    QByteArray g;
    if (colon > 0) g = guidFromHex(QString::fromLatin1(line.mid(colon + 1, (slash > 0 ? slash : int(line.size())) - colon - 1)));
    if (g.size() != 16) { s->abort(); s->deleteLater(); return; }
    if (g == m_guid) {   // [share-gnut] round 2: we pushed ourselves: no download from our own files
        ++m_stats.selfDropped;
        qCDebug(lcGnut).noquote() << "GIV with our own servent GUID dropped";
        s->abort();
        s->deleteLater();
        return;
    }
    // the GIV may carry bytes after the blank line? (no: the pusher waits for our request)
    auto it = m_pushWaits.find(g);
    while (it != m_pushWaits.end() && it.key() == g) {
        PushWait w = *it;
        it = m_pushWaits.erase(it);
        if (w.src) { w.src->acceptPushedSocket(s); return; }
        if (w.browse) { w.browse->startWithSocket(s); return; }
    }
    qCDebug(lcGnut).noquote() << "unexpected GIV from" << userText(s->peerAddress().toString());
    s->abort();
    s->deleteLater();
}

// ---------------------------------------------------------------- shared files
void GnutellaPlugin::setSharedFiles(const QList<mx::SharedFile> &files)
{
    m_shared.clear();
    for (const mx::SharedFile &f : files) {
        if (f.size <= 0 || f.name.isEmpty()) continue;
        m_shared << f;
    }
    rebuildShareIndex();
    scheduleQrpUpdate();
    dropUnshared();
}

// [net-3] a file that left the shares: a running upload of it stops (the row says why) and its
// queued clients leave the queue; query answers, browse and requests by hash already use the new list
void GnutellaPlugin::dropUnshared()
{
    QSet<QString> paths;
    for (const mx::SharedFile &f : std::as_const(m_shared)) paths.insert(f.path);
    auto stillShared = [this, &paths](const QByteArray &sha1, const QString &path) {
        mx::SharedFile f;
        if (sha1.size() == 20) return sharedBySha1(sha1, &f);   // the library also serves a running download
        return paths.contains(path);
    };
    const QList<UploadSession *> sessions = m_sessions.values();
    for (UploadSession *s : sessions) {
        // a session whose last request was the file (sending, or between requests on a kept connection)
        if (s->file().path.isEmpty() && s->file().hashes.sha1.isEmpty()) continue;
        if (!stillShared(s->file().hashes.sha1, s->file().path)) {
            log(QStringLiteral("upload of %1 stopped: no longer shared").arg(userText(s->file().name)));
            s->stopNotShared(m_ctx.library && m_ctx.library->offHere(s->file().hashes));   // [net-611] or its folder is off here
        }
    }
    bool changed = false;
    for (int i = int(m_uploadQueue.size()) - 1; i >= 0; --i) {
        const QByteArray id = QByteArray::fromHex(m_uploadQueue[i].key.section(QLatin1Char('/'), 1).toLatin1());
        const bool kept = id.size() == 20 ? stillShared(id, QString()) : paths.contains(QString::fromUtf8(id));
        if (kept) continue;
        const QueueEntry e = m_uploadQueue.takeAt(i);
        mx::FileHashes asked;   // [net-611] what it waited for: shared still, only its folder is off for Gnutella?
        if (id.size() == 20) asked.sha1 = id;
        if (e.session && e.session->uploadId() == e.uploadId)
            e.session->stopNotShared(m_ctx.library && !asked.isEmpty() && m_ctx.library->offHere(asked));
        else if (!e.uploadId.isEmpty()) reportUploadFinished(e.uploadId);
        changed = true;
    }
    if (changed) {
        for (QueueEntry &o : m_uploadQueue) o.reportedRank = -1;
        reportUploadQueue();
    }
}

void GnutellaPlugin::rebuildShareIndex()
{
    const QHash<QByteArray, int> before = m_bySha1;
    m_sharedLower.clear();
    m_byIndex.clear();
    m_bySha1.clear();
    m_byTth.clear();
    m_browseCache.clear();
    m_qrp.clear();
    for (int i = 0; i < m_shared.size(); ++i) {
        const mx::SharedFile &f = m_shared[i];
        quint32 idx = m_pathIndex.value(f.path, 0);
        if (!idx) { idx = m_nextIndex++; m_pathIndex.insert(f.path, idx); }
        m_byIndex.insert(idx, i);
        if (f.hashes.sha1.size() == 20) {
            m_bySha1.insert(f.hashes.sha1, i);
            m_qrp.addUrn(sha1Urn(f.hashes.sha1));
        }
        if (f.hashes.tth.size() == 24) m_byTth.insert(f.hashes.tth, i);
        m_sharedLower << splitKeywords(f.name).join(QLatin1Char(' '));
        m_qrp.addFileName(f.name);
    }
    const QByteArray digest = QCryptographicHash::hash(QByteArray(reinterpret_cast<const char *>(m_qrp.present().bits()), (m_qrp.nslots() + 7) / 8),
                                                       QCryptographicHash::Sha1);
    // [share-gnut] a new generation when the table's content changed; a file that came now entered this
    // one (a table is always sent whole, so a link that got this generation or a later one has the file)
    if (digest != m_qrpDigest) ++m_qrpGeneration;
    m_qrpDigest = digest;
    for (auto it = m_traces.begin(); it != m_traces.end();) it = m_bySha1.contains(it.key()) ? std::next(it) : m_traces.erase(it);
    for (auto it = m_bySha1.constBegin(); it != m_bySha1.constEnd(); ++it) {
        FileTrace &t = m_traces[it.key()];
        if (!before.contains(it.key()) || t.qrpGeneration == 0) t.qrpGeneration = m_qrpGeneration;
    }
}

QrpReach GnutellaPlugin::qrpReach(const QByteArray &sha1) const
{
    QrpReach r;
    r.generation = m_qrpGeneration;
    r.fileGeneration = m_bySha1.contains(sha1) ? m_traces.value(sha1).qrpGeneration : 0;
    for (UltrapeerConnection *c : connectedUps()) {
        ++r.ultrapeers;
        if (!r.fileGeneration || !c->qrpSentAt || c->qrpSentGeneration < r.fileGeneration) continue;
        ++r.sentTo;
        if (!r.firstSentAt || c->qrpSentAt < r.firstSentAt) r.firstSentAt = c->qrpSentAt;
        r.lastSentAt = qMax(r.lastSentAt, c->qrpSentAt);
    }
    return r;
}

// [share-gnut] [pubview] where a shared file stands on Gnutella, from what this run counted. A file is in our
// list once it is in the share index; it can be found by the ultrapeers' search tables only once a table that
// holds it went out (confirmedBy / outOf = "in the table sent to N of M ultrapeers", since = the last such
// send). Firewalled without a push proxy is said as the reason, not as "not possible": a downloader can still
// reach us with a PUSH routed back along the path of our hit, for as long as the ultrapeers keep that route,
// and the next ultrapeer may become a proxy. O(ultrapeers), no I/O.
mx::PublishInfo GnutellaPlugin::publishInfo(const mx::SharedFile &f) const
{
    using mx::PublishInfo;
    using mx::PublishReason;
    using mx::PublishState;
    if (!m_started || connectedCount() == 0) return PublishInfo::make(mx::Net::Gnutella, PublishState::Off, PublishReason::GnutNoUltrapeer);
    if (f.hashes.sha1.size() != 20 || !m_bySha1.contains(f.hashes.sha1))
        return PublishInfo::make(mx::Net::Gnutella, PublishState::NotKnown);   // not in our list (yet): we cannot tell more
    const QrpReach r = qrpReach(f.hashes.sha1);
    PublishInfo i = r.sentTo > 0 ? PublishInfo::make(mx::Net::Gnutella, PublishState::InOurList)
                                 : PublishInfo::make(mx::Net::Gnutella, PublishState::Waiting, PublishReason::GnutTableNotSent);
    i.confirmedBy = r.sentTo;
    i.outOf = r.ultrapeers;
    if (r.lastSentAt > 0) i.since = QDateTime::fromSecsSinceEpoch(r.lastSentAt);
    if (r.sentTo > 0 && firewalled() && pushProxyCount() == 0) i.reason = PublishReason::GnutNoPushProxy;
    const FileTrace t = m_traces.value(f.hashes.sha1);
    // requests: every ask for this file we saw (a search we answered with it, a PUSH, a GET); a GET can still be
    // queued, so uploads started are not counted here, the bytes are
    i.evidence.requests = qint64(t.hitsSent) + t.pushes + t.gets;
    const qint64 last = qMax(t.lastHit, qMax(t.lastPush, t.lastGet));
    if (last > 0) i.evidence.lastRequest = QDateTime::fromSecsSinceEpoch(last);
    i.evidence.bytesUploaded = t.bytesUp;
    if (t.lastUpload > 0) i.evidence.lastUpload = QDateTime::fromSecsSinceEpoch(t.lastUpload);
    return i;
}

QList<QrpLink> GnutellaPlugin::qrpLinks() const
{
    QList<QrpLink> l;
    for (UltrapeerConnection *c : connectedUps()) l << QrpLink{c->id(), c->qrpSentAt, c->qrpSentGeneration};
    return l;
}

void GnutellaPlugin::noteFileEvent(const QByteArray &sha1, FileEvent e)
{
    auto it = m_traces.find(sha1);
    if (it == m_traces.end()) return;   // not one of the files shared now (a running download's data is served too)
    const qint64 now = nowSecs();
    switch (e) {
    case FileEvent::Hit: ++it->hitsSent; it->lastHit = now; break;
    case FileEvent::Push: ++it->pushes; it->lastPush = now; break;
    case FileEvent::Get: ++it->gets; it->lastGet = now; break;
    }
}

void GnutellaPlugin::noteFileRequest(const mx::SharedFile &f) { noteFileEvent(f.hashes.sha1, FileEvent::Get); }

void GnutellaPlugin::noteFileBytes(const mx::SharedFile &f, qint64 bytes)
{
    auto it = m_traces.find(f.hashes.sha1);
    if (it == m_traces.end() || bytes <= 0) return;
    it->bytesUp += bytes;
    it->lastUpload = nowSecs();
}

void GnutellaPlugin::scheduleQrpUpdate() { if (!m_qrpTimer.isActive()) m_qrpTimer.start(); }

bool GnutellaPlugin::sharedBySha1(const QByteArray &sha1, mx::SharedFile *out)
{
    auto it = m_bySha1.constFind(sha1);
    if (it != m_bySha1.constEnd()) { *out = m_shared[*it]; return true; }
    // a running download's verified data (partial file sharing) is served by the library too
    if (m_ctx.library) {
        mx::FileHashes h;
        h.sha1 = sha1;
        return m_ctx.library->findByHash(h, out) && out->size > 0;
    }
    return false;
}

bool GnutellaPlugin::sharedByTth(const QByteArray &tth, mx::SharedFile *out)
{
    auto it = m_byTth.constFind(tth);
    if (it == m_byTth.constEnd()) return false;
    *out = m_shared[*it];
    return true;
}

bool GnutellaPlugin::sharedByIndex(quint32 index, mx::SharedFile *out)
{
    auto it = m_byIndex.constFind(index);
    if (it == m_byIndex.constEnd()) return false;
    *out = m_shared[*it];
    return true;
}

quint32 GnutellaPlugin::indexOf(const mx::SharedFile &f) { return m_pathIndex.value(f.path, 0); }

bool GnutellaPlugin::browseAllowed(const HostPort &peer)
{
    Q_UNUSED(peer)
    if (!setting(QString(keys::gnutella::BrowseHost), true).toBool()) return false;
    // "hotlist" cannot be mapped to anonymous Gnutella peers: only "everyone" allows browsing
    const QString who = setting(QString(keys::messages::AllowBrowse), QStringLiteral("everyone")).toString();
    return who.isEmpty() || who == QLatin1String("everyone");
}

QList<QByteArray> GnutellaPlugin::browsePackets()
{
    ++m_stats.browsesServed;
    if (!m_browseCache.isEmpty() || m_shared.isEmpty()) return m_browseCache;
    HitTrailer t;
    t.serventGuid = m_guid;
    t.firewalled = firewalled();
    t.busy = slotsBusy();
    t.uploaded = m_uploadsDone > 0;
    t.browseHost = true;
    t.tls = tlsAdvertised();   // [enc-1]
    for (UltrapeerConnection *c : connectedUps()) if (c->pushProxyAddr.isValid()) t.pushProxies << c->pushProxyAddr;
    const QByteArray guid = randomGuid(true);
    QList<HitResult> batch;
    const auto flush = [&] {
        if (batch.isEmpty()) return;
        Message m = Message::make(MsgQueryHit, buildQueryHitPayload(selfAddress(), ourSpeedKbps(), batch, t), 1, guid);
        m_browseCache << m.encode();
        batch.clear();
    };
    for (int i = 0; i < m_shared.size() && i < 20000; ++i) {
        const mx::SharedFile &f = m_shared[i];
        HitResult r;
        r.index = m_pathIndex.value(f.path);
        r.size = quint64(f.size);
        r.name = f.name;
        r.hashes.sha1 = f.hashes.sha1;
        r.hashes.tth = f.hashes.tth;
        batch << r;
        if (batch.size() >= 16) flush();
    }
    flush();
    return m_browseCache;
}

// ---------------------------------------------------------------- answering queries
void GnutellaPlugin::onQuery(UltrapeerConnection *c, const Message &m)
{
    if (m_seenQueries.contains(m.guid)) return;         // duplicate (several ultrapeers route the same query)
    ++m_stats.queriesSeen;
    m_seenQueries.insert(m.guid);
    m_seenOrder << m.guid;
    while (m_seenOrder.size() > 20000) m_seenQueries.remove(m_seenOrder.takeFirst());
    if (m_shared.isEmpty() || m_queryGuids.contains(m.guid)) return;
    QueryMsg q;
    if (!parseQuery(m.payload, &q)) return;
    if (m_stats.queriesSeen <= 30)
        log(QStringLiteral("query routed to us by %1 (hops %2): \"%3\"%4").arg(userText(c->id()), QString::number(m.hops), userText(q.effectiveText().left(60)), q.sha1s.isEmpty() ? QString() : QStringLiteral(" + ") + sha1Urn(q.sha1s.first())));
    // [share-gnut] neither side could connect (both firewalled, and no firewall-to-firewall transfer here):
    // not answered, but counted, and whether we had a file for it (the search stops at the first one)
    const bool bothFirewalled = q.firewalled() && firewalled();
    const int most = bothFirewalled ? 1 : 64;
    QList<int> matches;
    for (const QByteArray &sha1 : q.sha1s) {
        auto it = m_bySha1.constFind(sha1);
        if (it != m_bySha1.constEnd() && !matches.contains(*it)) matches << *it;
    }
    if (matches.isEmpty()) {
        const QString text = q.effectiveText();
        const QStringList words = splitKeywords(text);
        int total = 0;
        for (const QString &w : words) total += int(w.size());
        const bool searchable = !text.trimmed().isEmpty() && text != QLatin1String("\\") && !words.isEmpty() && total >= 2 && words.size() <= 16;
        for (int i = 0; searchable && i < m_sharedLower.size() && matches.size() < most; ++i) {
            const QString &n = m_sharedLower[i];
            bool all = true;
            for (const QString &w : words) if (!n.contains(w)) { all = false; break; }
            if (all) matches << i;
        }
    }
    if (bothFirewalled) {
        ++m_stats.queriesBothFirewalled;
        if (!matches.isEmpty()) ++m_stats.queriesBothFirewalledMatched;
        qCDebug(lcGnut).noquote() << "query not answered, both sides firewalled" << (matches.isEmpty() ? "(no file of ours)" : "(we have a file for it)");
        return;
    }
    if (matches.isEmpty()) return;
    HitTrailer t;
    t.serventGuid = m_guid;
    t.firewalled = firewalled();
    t.busy = slotsBusy();
    t.uploaded = m_uploadsDone > 0;
    t.browseHost = browseAllowed(HostPort());
    t.tls = tlsAdvertised();   // [enc-1]
    for (UltrapeerConnection *u : connectedUps()) if (u->pushProxyAddr.isValid()) t.pushProxies << u->pushProxyAddr;
    HostPort self = selfAddress();
    if (!self.ip) {
        bool ok = false;
        self.ip = ipFromString(c->remoteIpSeen(), &ok);
    }
    QList<HitResult> batch;
    int sent = 0, dropped = 0;
    const quint8 ttl = quint8(qBound(1, int(m.hops) + 2, 10));
    const auto flush = [&] {
        if (batch.isEmpty()) return;
        // [share-gnut] only what the link took counts: a congested link drops hits (low priority)
        if (c->send(Message::make(MsgQueryHit, buildQueryHitPayload(self, ourSpeedKbps(), batch, t), ttl, m.guid), true)) {
            sent += int(batch.size());
            for (const HitResult &r : std::as_const(batch)) noteFileEvent(r.hashes.sha1, FileEvent::Hit);
        } else {
            dropped += int(batch.size());
        }
        batch.clear();
    };
    for (int i : matches) {
        const mx::SharedFile &f = m_shared[i];
        HitResult r;
        r.index = m_pathIndex.value(f.path);
        r.size = quint64(f.size);
        r.name = f.name;
        r.hashes.sha1 = f.hashes.sha1;
        r.hashes.tth = f.hashes.tth;
        if (!f.hashes.sha1.isEmpty()) {
            const QList<HostPort> alts = altLocsFor(f.hashes.sha1, HostPort());
            r.altLocs = alts.mid(0, 5);
        }
        batch << r;
        if (batch.size() >= 10) flush();
    }
    flush();
    m_stats.hitsDropped += dropped;
    if (sent == 0) {
        qCDebug(lcGnut).noquote() << "query" << userText(q.effectiveText().left(60)) << "matched" << dropped << "files, every hit dropped: the link to" << userText(c->id()) << "is congested";
        return;
    }
    ++m_stats.queriesAnswered;
    emit incomingSearches(1);   // [glue-2] SPM figure; [res-1] a query answered with our files, not one seen
    m_stats.hitsSent += sent;
    // [iss-6] one line a minute in the log (logAnsweredSummary), not one line per query (several a second)
    ++m_answeredSinceLog;
    m_hitsSinceLog += sent;
    qCDebug(lcGnut).noquote() << "answered query" << userText(q.effectiveText().left(60)) << "with" << sent << "results via" << userText(c->id())
                              << (dropped ? QStringLiteral("(%1 dropped: congested)").arg(dropped) : QString());
}

// ---------------------------------------------------------------- PUSH (we are the target)
static constexpr int kMaxPushDials = 8;   // connect-backs at once

// [share-gnut] One PUSH connect-back. It owns its socket (a child) and its timer until the socket is
// connected, when an upload session takes the socket, or until it is given up. Whatever ends it, the
// plugin's pushConnected() or pushGivenUp() runs once and takes it out of m_pushDials: the count of
// connect-backs in flight is the size of that set. Before, the count went down only on "connected" or
// "errorOccurred", and the timeout only aborted the socket: an abort() while connecting emits neither,
// for a plain QTcpSocket (tst_gnutella_share plainAbortWhileConnectingIsSilent) as for our TlsSocket, so
// every push whose SYN went unanswered kept one count and one socket, and after 8 of them every PUSH
// was dropped until a restart.
class PushDial : public QObject {
public:
    explicit PushDial(QObject *parent) : QObject(parent) { timer.setSingleShot(true); }
    QTcpSocket *sock = nullptr;
    QTimer timer;
    QByteArray giv;
    QString file;          // the first 8 characters of the file's SHA-1, or "index N"
    bool tls = false;
};

static QString fileTag(const mx::SharedFile &f)
{
    return f.hashes.sha1.size() == 20 ? mx::hash::toBase32(f.hashes.sha1).left(8) : QString();
}

void GnutellaPlugin::onPush(UltrapeerConnection *c, const Message &m)
{
    PushMsg p;
    if (!parsePush(m.payload, &p) || p.serventGuid != m_guid) { ++m_stats.pushesNotOurs; return; }
    ++m_stats.pushesReceived;
    const HostPort target{p.ip, p.port};
    // [share-gnut] every PUSH that does not lead to a connect-back is counted by its reason (one summary
    // line a minute, logAnsweredSummary) and said at debug level
    const auto drop = [&](int &counter, const char *why) {
        ++counter;
        qCDebug(lcGnut).noquote() << "PUSH for index" << p.index << "from" << userText(target.toString()) << "dropped:" << why;
    };
    if (!target.isValid() || isBogonIp(target.ip)) return drop(m_stats.pushesBadAddress, "no usable address");
    if (!isRoutableIp(target.ip) && isRoutableIp(c->address().ip)) return drop(m_stats.pushesBadAddress, "a private address from the Internet");
    const QString key = target.toString() + QLatin1Char('/') + QString::number(p.index);
    if (m_recentPushes.contains(key)) return drop(m_stats.pushesRepeated, "the same push within 30 s");
    if (isSelf(target)) return drop(m_stats.selfDropped, "it asks us to connect to ourselves");   // [share-gnut] round 2
    if (m_pushDials.size() >= kMaxPushDials) return drop(m_stats.pushesOverLimit, "8 connect-backs are running");
    m_recentPushes.insert(key, nowSecs());
    mx::SharedFile f;
    QString name = QStringLiteral("browse");
    const bool known = sharedByIndex(p.index, &f);
    if (known) {
        name = f.name;
        noteFileEvent(f.hashes.sha1, FileEvent::Push);
    } else {
        // a browse (index 0 or a special one), or an index of an older list: the pusher asks by hash or
        // browses on the connection; served like any other
        ++m_stats.pushesUnknownIndex;
    }
    const bool tls = p.tls && tlsMode() != TlsMode::Off;
    auto *d = new PushDial(this);
    d->tls = tls;
    d->file = known && !fileTag(f).isEmpty() ? QStringLiteral("file ") + fileTag(f) : QStringLiteral("index %1").arg(p.index);
    d->giv = "GIV " + QByteArray::number(p.index) + ':' + guidHex(m_guid).toLatin1() + '/' + name.toUtf8() + "\n\n";
    d->sock = newSocket(p.tls, d);   // [enc-1]
    m_pushDials.insert(d);
    log(QStringLiteral("PUSH for %1: connecting back%2").arg(d->file, tls ? QStringLiteral(" with TLS") : QString()));
    qCDebug(lcGnut).noquote() << "PUSH for" << d->file << "from" << userText(target.toString());
    QTcpSocket *s = d->sock;
    connect(s, &QTcpSocket::connected, d, [this, d] { pushConnected(d); });
    connect(s, &QTcpSocket::errorOccurred, d, [this, d](QAbstractSocket::SocketError) {
        pushGivenUp(d, false, d->sock ? d->sock->errorString() : QString());
    });
    // an abort() or close() while connecting says nothing else
    connect(s, &QAbstractSocket::stateChanged, d, [this, d](QAbstractSocket::SocketState st) {
        if (st == QAbstractSocket::UnconnectedState) pushGivenUp(d, false, QStringLiteral("closed"));
    });
    connect(s, &QObject::destroyed, d, [this, d] { d->sock = nullptr; pushGivenUp(d, false, QStringLiteral("socket destroyed")); });
    connect(&d->timer, &QTimer::timeout, d, [this, d] { pushGivenUp(d, true, QStringLiteral("timeout")); });
    d->timer.start(m_pushTimeoutMs);
    s->connectToHost(QHostAddress(target.ip), target.port);
}

void GnutellaPlugin::pushConnected(PushDial *d)
{
    if (!m_pushDials.remove(d)) return;
    d->timer.stop();
    QTcpSocket *s = d->sock;
    d->sock = nullptr;
    d->deleteLater();
    if (!s) return;
    s->disconnect(d);
    s->setParent(this);
    s->write(d->giv);
    ++m_stats.givsSent;
    qCDebug(lcGnut).noquote() << "GIV sent for" << d->file << "to" << userText(s->peerAddress().toString()) << (d->tls ? "(TLS)" : "");
    if (m_sessions.size() >= kMaxSessions) { s->abort(); s->deleteLater(); return; }
    auto *u = new UploadSession(this, s, QByteArray(), true, this);
    m_sessions.insert(u);
    connect(u, &UploadSession::finished, this, [this, u] { m_sessions.remove(u); });
}

void GnutellaPlugin::pushGivenUp(PushDial *d, bool timedOut, const QString &why)
{
    if (!m_pushDials.remove(d)) return;
    d->timer.stop();
    if (timedOut) ++m_stats.pushTimedOut;
    else ++m_stats.pushConnectFailed;
    if (QTcpSocket *s = d->sock) {
        qCDebug(lcGnut).noquote() << "PUSH connect-back for" << d->file << "to" << userText(s->peerName().isEmpty() ? s->peerAddress().toString() : s->peerName())
                                  << (timedOut ? "timed out" : "failed:") << (timedOut ? QString() : userText(why));
        s->disconnect(d);
        s->abort();
    }
    d->deleteLater();   // the socket with it
}

void GnutellaPlugin::dropPushDials()
{
    const QSet<PushDial *> dials = std::exchange(m_pushDials, {});
    for (PushDial *d : dials) {
        d->timer.stop();
        if (d->sock) { d->sock->disconnect(d); d->sock->abort(); }
        d->deleteLater();
    }
}

// ---------------------------------------------------------------- upload slots / queue
int GnutellaPlugin::acquireSlot(UploadSession *s, const QString &key, const QString &parqId, QueueInfo *q)
{
    const qint64 now = nowSecs();
    bool changed = false;
    for (int i = int(m_uploadQueue.size()) - 1; i >= 0; --i)
        if (now - m_uploadQueue[i].lastPoll > 180) {
            const QString row = m_uploadQueue[i].uploadId;
            const bool live = m_uploadQueue[i].session && m_uploadQueue[i].session->uploadId() == row;
            m_uploadQueue.removeAt(i);
            if (!row.isEmpty() && !live) reportUploadFinished(row);   // [glue-3] gone: drop the Queued row
            changed = true;
        }
    if (m_slotHolders.contains(s)) return 1;
    {   // [glue-3] cancelled locally a moment ago: refuse
        const auto b = m_uploadBlocked.constFind(key);
        if (b != m_uploadBlocked.constEnd()) {
            if (*b > now) return -1;
            m_uploadBlocked.remove(key);
        }
    }
    int pos = -1;
    for (int i = 0; i < m_uploadQueue.size(); ++i)
        if (m_uploadQueue[i].key == key || (!parqId.isEmpty() && m_uploadQueue[i].id == parqId)) { pos = i; break; }
    const int nslots = uploadSlots();
    mx::UploadSlots *pool = slotPool();   // [net-3] one total with the OctoMX network and eD2k
    const int pollSec = qBound(1, setting(QStringLiteral("gnutella/uploadQueuePollSec"), 30).toInt(), 40);
    if (pool) pool->setWaiting(mx::Net::Gnutella, int(m_uploadQueue.size()) + (pos < 0 ? 1 : 0), (pollSec + 10) * 1000);
    const int free = pool ? (nslots > 0 ? pool->available(mx::Net::Gnutella) : 0) : nslots - int(m_slotHolders.size());
    const bool forced = pos >= 0 && m_uploadQueue[pos].forced;   // [glue-3] "Start Transfer"
    if (forced || (free > 0 && (pos < 0 ? m_uploadQueue.size() < free : pos < free))) {
        if (pos >= 0) {
            q->rowId = m_uploadQueue[pos].uploadId;   // the session continues the queued row
            m_uploadQueue.removeAt(pos);
            for (QueueEntry &o : m_uploadQueue) o.reportedRank = -1;
            changed = true;
        }
        m_slotHolders.insert(s);
        if (pool) {
            pool->acquire(mx::Net::Gnutella, QStringLiteral("gnut-%1").arg(quintptr(s)), true);
            pool->setWaiting(mx::Net::Gnutella, int(m_uploadQueue.size()), (pollSec + 10) * 1000);
        }
        if (changed) reportUploadQueue();
        return 1;
    }
    if (pos < 0) {
        if (m_uploadQueue.size() >= setting(QStringLiteral("gnutella/uploadQueueSize"), kQueueMax).toInt()) {
            if (changed) reportUploadQueue();
            return -1;
        }
        QueueEntry e;
        e.key = key;
        e.id = QString::fromLatin1(randomGuid(false).toHex()).toUpper();
        e.uploadId = s->uploadId();   // the asking session's row becomes the queue row
        m_uploadQueue << e;
        sortUploadQueue();
        for (int i = 0; i < m_uploadQueue.size(); ++i)
            if (m_uploadQueue[i].id == e.id) pos = i;
        changed = true;
    }
    QueueEntry &e = m_uploadQueue[pos];
    e.session = s;
    e.lastPoll = now;
    if (e.uploadId.isEmpty()) e.uploadId = s->uploadId();
    q->rowId = e.uploadId;
    e.info = s->transferInfo();
    e.info.id = e.uploadId;
    e.reportedRank = pos + 1;   // the session reports its own row right now
    q->present = true;
    q->position = pos + 1;
    q->length = int(m_uploadQueue.size());
    q->limit = nslots;
    q->pollMin = qBound(1, setting(QStringLiteral("gnutella/uploadQueuePollSec"), 30).toInt(), 40);
    q->pollMax = q->pollMin * 4;
    q->lifetime = q->pollMax;
    q->id = e.id;
    if (changed) reportUploadQueue();
    return 0;
}

// ---------------------------------------------------------------- [glue-3] queue rows + control
void GnutellaPlugin::sortUploadQueue()
{
    std::stable_sort(m_uploadQueue.begin(), m_uploadQueue.end(),
                     [](const QueueEntry &a, const QueueEntry &b) { return a.priority > b.priority; });
}

void GnutellaPlugin::reportUploadQueue()
{
    const int n = int(m_uploadQueue.size());
    for (int i = 0; i < n; ++i) {
        QueueEntry &e = m_uploadQueue[i];
        if (e.uploadId.isEmpty() || e.reportedRank == i + 1) continue;
        e.reportedRank = i + 1;
        mx::TransferInfo t = e.info;
        t.id = e.uploadId;
        t.isUpload = true;
        t.state = mx::TransferState::Queued;
        t.statusText = MX_TT("Queued (%1 of %2)").num(i + 1).num(n);
        t.queuePosition = i + 1;
        t.priority = e.priority;
        t.rateUpBps = 0;
        if (!t.sources.isEmpty()) t.sources[0].statusText = t.statusText;
        reportUpload(t);
    }
}

QStringList GnutellaPlugin::queuedUploadIds() const
{
    QStringList out;
    for (const QueueEntry &e : m_uploadQueue) out << e.uploadId;
    return out;
}

bool GnutellaPlugin::startUploadNow(const QString &uploadId)
{
    for (QueueEntry &e : m_uploadQueue) {
        if (e.uploadId != uploadId) continue;
        // HTTP: the client must ask again; it gets the slot at its next poll (≤ pollMin seconds)
        e.forced = true;
        e.priority = 1;
        sortUploadQueue();
        for (QueueEntry &o : m_uploadQueue) o.reportedRank = -1;
        reportUploadQueue();
        return true;
    }
    const QPointer<UploadSession> s = m_uploads.value(uploadId);
    return s && s->transferring();
}

bool GnutellaPlugin::setUploadPriority(const QString &uploadId, int priority)
{
    for (QueueEntry &e : m_uploadQueue) {
        if (e.uploadId != uploadId) continue;
        e.priority = qBound(-1, priority, 1);
        sortUploadQueue();
        for (QueueEntry &o : m_uploadQueue) o.reportedRank = -1;
        reportUploadQueue();
        return true;
    }
    return m_uploads.value(uploadId) != nullptr;   // a running upload: nothing to reorder
}

void GnutellaPlugin::releaseSlot(UploadSession *s)
{
    if (m_slotHolders.remove(s)) ++m_uploadsDone;
    if (m_ctx.uploadSlots) m_ctx.uploadSlots->release(QStringLiteral("gnut-%1").arg(quintptr(s)));   // [net-3]
    for (int i = int(m_uploadQueue.size()) - 1; i >= 0; --i)
        if (m_uploadQueue[i].session == s && m_uploadQueue[i].session) { /* keep: PARQ clients reconnect */ }
}

void GnutellaPlugin::cancelUpload(const QString &uploadId)
{
    for (int i = 0; i < m_uploadQueue.size(); ++i) {   // [glue-3] a queued client
        if (m_uploadQueue[i].uploadId != uploadId) continue;
        const QueueEntry e = m_uploadQueue.takeAt(i);
        m_uploadBlocked.insert(e.key, nowSecs() + 600);
        if (e.session && e.session->uploadId() == uploadId) e.session->cancel();
        else reportUploadFinished(uploadId);
        for (QueueEntry &o : m_uploadQueue) o.reportedRank = -1;
        reportUploadQueue();
        return;
    }
    const QPointer<UploadSession> s = m_uploads.value(uploadId);
    if (s) {
        if (!s->slotKey().isEmpty()) m_uploadBlocked.insert(s->slotKey(), nowSecs() + 600);
        s->cancel();
    }
}

void GnutellaPlugin::reportUploadFinished(const QString &id)
{
    m_uploads.remove(id);
    emit uploadFinished(id);
}

void GnutellaPlugin::noteIncomingHttp(const HostPort &peer, const QString &what)
{
    ++m_stats.incomingHttp;
    qCInfo(lcGnut).noquote() << "HTTP from" << userText(peer.toString()) << userText(what);

}

void GnutellaPlugin::reportUpload(const mx::TransferInfo &t)
{
    if (!m_uploads.contains(t.id)) {
        for (UploadSession *s : std::as_const(m_sessions))
            if (s->uploadId() == t.id) { m_uploads.insert(t.id, s); break; }
    }
    emit uploadChanged(t);
}

QList<HostPort> GnutellaPlugin::altLocsFor(const QByteArray &sha1, const HostPort &exclude)
{
    QList<HostPort> out;
    for (const HostPort &h : m_altLocs.value(sha1)) if (h.ip != exclude.ip) out << h;
    return out;
}

void GnutellaPlugin::addAltLocs(const QByteArray &sha1, const QList<HostPort> &hosts)
{
    if (!m_bySha1.contains(sha1)) return;
    QList<HostPort> &l = m_altLocs[sha1];
    for (const HostPort &h : hosts) {
        if (!isRoutableIp(h.ip) || l.contains(h)) continue;
        l.prepend(h);
    }
    while (l.size() > 20) l.removeLast();
    if (m_altLocs.size() > 1000) m_altLocs.clear();
}

// ---------------------------------------------------------------- THEX cache
namespace {
class ThexJob : public QRunnable {
public:
    ThexJob(mx::LibraryAccess *lib, mx::SharedFile f, std::function<void(QByteArray, QByteArray)> done)
        : m_lib(lib), m_f(std::move(f)), m_done(std::move(done)) {}
    void run() override
    {
        mx::hash::TigerTree tree(1 << 17);
        qint64 off = 0;
        const qint64 chunk = 1024 * 1024;
        while (off < m_f.size) {
            const QByteArray d = m_lib->read(m_f.hashes, off, qMin(chunk, m_f.size - off));
            if (d.isEmpty()) { m_done(QByteArray(), QByteArray()); return; }
            tree.update(d);
            off += d.size();
        }
        const QByteArray root = tree.finish();
        const int depth = thexGoodDepth(m_f.size);
        QList<QList<QByteArray>> levels;
        for (int dd = 0; dd <= depth; ++dd) {
            const QList<QByteArray> l = tree.level(dd);
            if (l.isEmpty()) break;
            levels << l;
        }
        m_done(root, buildThex(m_f.size, levels));
    }
private:
    mx::LibraryAccess *m_lib;
    mx::SharedFile m_f;
    std::function<void(QByteArray, QByteArray)> m_done;
};
} // namespace

QByteArray GnutellaPlugin::tthFor(const mx::SharedFile &f)
{
    if (f.hashes.tth.size() == 24) return f.hashes.tth;
    auto it = m_thex.constFind(f.hashes.sha1);
    return it == m_thex.constEnd() ? QByteArray() : it->root;
}

QByteArray GnutellaPlugin::thexFor(const mx::SharedFile &f, int *retryAfter)
{
    *retryAfter = 0;
    if (f.hashes.sha1.isEmpty() || !m_ctx.library) return {};
    ThexEntry &e = m_thex[f.hashes.sha1];
    e.lastUse = nowSecs();
    if (!e.dime.isEmpty()) return e.dime;
    if (!e.computing) {
        e.computing = true;
        std::shared_ptr<bool> alive = m_alive;
        QPointer<GnutellaPlugin> self(this);
        const QByteArray sha1 = f.hashes.sha1;
        auto *job = new ThexJob(m_ctx.library, f, [alive, self, sha1](QByteArray root, QByteArray dime) {
            if (!*alive) return;
            QMetaObject::invokeMethod(self.data(), [self, alive, sha1, root, dime] {
                if (!self || !*alive) return;
                ThexEntry &x = self->m_thex[sha1];
                x.computing = false;
                x.root = root;
                x.dime = dime;
                qCInfo(lcGnut).noquote() << "THEX tree ready for" << sha1Urn(sha1) << dime.size() << "bytes";
            }, Qt::QueuedConnection);
        });
        QThreadPool::globalInstance()->start(job);
        // keep the cache small
        if (m_thex.size() > 64) {
            auto oldest = m_thex.begin();
            for (auto it = m_thex.begin(); it != m_thex.end(); ++it)
                if (!it->computing && it->lastUse < oldest->lastUse) oldest = it;
            if (!oldest->computing && oldest.key() != f.hashes.sha1) m_thex.erase(oldest);
        }
    }
    *retryAfter = int(qBound<qint64>(1LL, 1LL + f.size / (50LL * 1024 * 1024), 60LL));   // ~50 MB/s hashing
    return {};
}

} // namespace mx::gnut

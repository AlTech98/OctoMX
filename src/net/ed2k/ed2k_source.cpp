// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed2k_source.h"
#include "ed2k_core.h"
#include "ed2k_io.h"
#include "ed2k_opcodes.h"
#include "ed2k_server.h"
#include "ed2k_trace.h"   // [aich-616] shortHash
#include "ed2k_upload.h"   // [kad-616] r4 UploadManager::queuedOn
#include "mx/log_text.h"
#include "mx/ui_text.h"
#include "mxhash/aich.h"   // [aich-616] kMaxRecoveryHashes

#include <QtCore/QtEndian>
#include <zlib.h>

namespace mx::ed2k {

static constexpr qint64 kDownloadTimeoutMs = 100000;   // eMule DOWNLOADTIMEOUT
static constexpr qint64 kReadyIdleMs = 60000;          // give the slot back if the engine sends nothing
static constexpr qint64 kCallbackTimeoutMs = 45000;
static constexpr qint64 kPhaseTimeoutMs = 60000;
static qint64 s_aichAnswerMs = Ed2kRangeSource::kAichAnswerMs;   // [aich-616] tests shorten it

void Ed2kRangeSource::setAichAnswerMsForTests(qint64 ms) { s_aichAnswerMs = ms; }

Ed2kRangeSource::Ed2kRangeSource(Ed2kCore *core, const QString &downloadId, const mx::FileHashes &h, qint64 size,
                                 const mx::SearchSource &src, const PeerDescriptor &peer, QObject *parent)
    : mx::RangeSource(parent), m_core(core), m_downloadId(downloadId), m_hashes(h), m_size(size), m_src(src), m_peer(peer)
{
    m_clock.start();
    m_peer.fileHash = h.ed2k;
    m_tick.setInterval(2000);
    connect(&m_tick, &QTimer::timeout, this, &Ed2kRangeSource::tick);
    m_core->registerSource(this);
}

Ed2kRangeSource::~Ed2kRangeSource()
{
    resetBlocks();
    if (m_pc) m_pc->setDownloadSink(nullptr, nullptr);
    m_core->unregisterSource(this);
}

mx::SearchSource Ed2kRangeSource::descriptor() const
{
    mx::SearchSource s = m_src;
    s.net = mx::Net::ED2K;
    if (s.uri.isEmpty() || !s.uri.startsWith(QLatin1String("ed2k-peer://"))) s.uri = formatPeerUri(m_peer);
    s.user.net = mx::Net::ED2K;
    if (m_peer.userHash.size() == 16) s.user.id = toHex(m_peer.userHash);
    else if (s.user.id.isEmpty()) s.user.id = m_peer.key();
    if (!m_remoteName.isEmpty()) s.user.name = m_remoteName;
    else if (m_pc && !m_pc->info().name.isEmpty()) s.user.name = m_pc->info().name;
    if (s.user.name.isEmpty()) s.user.name = m_peer.key();
    if (!m_peer.isLowId()) s.user.address = QStringLiteral("%1:%2").arg(ipToString(m_peer.ip)).arg(m_peer.port);
    s.connection = QStringLiteral("eD2k");
    if (!m_software.isEmpty()) s.extra.insert(QStringLiteral("client"), m_software);
    if (m_rank) s.extra.insert(QStringLiteral("queueRank"), m_rank);
    if (m_pc) s.extra.insert(QStringLiteral("obfuscated"), m_pc->obfuscated());
    else if (m_wasObfuscated) s.extra.insert(QStringLiteral("obfuscated"), true);
    return s;
}

QString Ed2kRangeSource::clientName() const { return m_software; }

QString Ed2kRangeSource::stateText() const
{
    return stateTyped().english();
}

mx::TypedText Ed2kRangeSource::stateTyped() const
{
    switch (m_phase) {
    case PIdle: return MX_TT("Idle");
    case PConnecting:
        // [kad-616] r6 waiting for the client's one connection, which another source of ours holds (eMule: A4AF)
        if (m_waitForConnection && !m_pc)
            //: eD2k source state: this client is busy with another file of ours on its one connection; this file's
            //: turn comes after that one (eMule calls it "Asked for another file")
            return MX_TT("Asked for another file");
        return MX_TT("Connecting...");
    case PWaitCallback: return MX_TT("Waiting for callback...");
    case PFileRequest: return MX_TT("Requesting file...");
    case PHashset: return MX_TT("Requesting hashset...");
    case PUploadRequest: return MX_TT("Asking for upload...");
    case PQueued:
    case PQueuedOffline:
        return m_rank ? MX_TT("Remotely Queued (%1)").num(m_rank) : MX_TT("Remotely Queued");
    case PNoParts: return MX_TT("No needed parts");
    case PDownloading: return m_reqActive ? MX_TT("Transferring") : MX_TT("Ready");
    case PFailed: return MX_TT("Failed: %1").arg(m_text);
    case PClosed: return MX_TT("Closed");
    }
    return mx::TypedText();
}

void Ed2kRangeSource::setPhase(Phase p, const mx::TypedText &text)
{
    m_phase = p;
    m_phaseSinceMs = m_clock.elapsed();
    if (!text.isEmpty() || p == PFailed) m_text = text;
    updateState();
}

void Ed2kRangeSource::updateState()
{
    State s = m_state;
    switch (m_phase) {
    case PIdle: s = Idle; break;
    case PConnecting: case PWaitCallback: case PFileRequest: case PHashset: case PUploadRequest: s = Connecting; break;
    case PQueued: case PQueuedOffline: case PNoParts: s = Queued; break;
    case PDownloading: s = m_reqActive ? Busy : Ready; break;
    case PFailed: s = Failed; break;
    case PClosed: s = Closed; break;
    }
    if (s != m_state) { m_state = s; emit stateChanged(); }
    else emit stateChanged();   // text changed (rank, phase), cheap for the engine
}

void Ed2kRangeSource::open()
{
    if (m_phase != PIdle && m_phase != PFailed) return;
    m_tick.start();
    if (m_size <= 0 || m_hashes.ed2k.size() != 16) { fail(MX_TT("no eD2k hash")); return; }
    m_core->ensureDownload(m_downloadId, m_hashes, m_size, QString());
    if (m_pc && m_pc->isOpen()) {
        if (m_pc->handshakeDone()) peerReady(m_pc);
        else setPhase(PConnecting);
        return;
    }
    // respect the re-ask interval even across RangeSource objects
    // (not for a transfer the user stopped and started again: its slot is gone, it is asked at once)
    const qint64 since = m_core->msSinceAsk(m_peer.key(), m_hashes.ed2k);
    if (since >= 0 && since < FILEREASKTIME_MS && !m_core->takeEarlyAsk(m_peer.key(), m_hashes.ed2k)) {
        m_nextReaskMs = m_clock.elapsed() + (FILEREASKTIME_MS - since);
        m_everQueued = true;
        setPhase(PQueuedOffline);
        return;
    }
    connectNow(true);
}

void Ed2kRangeSource::connectNow(bool allowObf)
{
    if (m_peer.needsKadCallback()) {
        // firewalled Kad source: ask it (directly over UDP, or through its buddy) to connect to us
        if (!m_core->canAcceptIncoming()) { fail(MX_TT("firewalled Kad source and we are firewalled")); return; }
        const bool ok = m_peer.directCallback ? m_core->sendDirectCallback(m_peer)
                                              : (m_core->kadBuddyCallback && m_core->kadBuddyCallback(m_peer, m_hashes.ed2k));
        if (!ok) { fail(MX_TT("Kad callback not possible")); return; }
        setPhase(PWaitCallback);
        return;
    }
    if (m_peer.isLowId()) {
        if (m_core->lowId() || !m_core->clientId()) { fail(MX_TT("LowID peer and we are LowID / offline")); return; }
        if (!m_core->servers()->requestCallback(m_peer.lowId, m_peer.serverIp, m_peer.serverPort)) {
            fail(MX_TT("LowID peer on another server"));
            return;
        }
        setPhase(PWaitCallback);
        return;
    }
    if (!m_core->acceptableSourceIp(m_peer.ip)) { fail(MX_TT("address not allowed")); return; }
    // [kad-616] connected with it already (our Kad buddy, a client downloading from us): asked on that connection, as
    // eMule does (UpDownClient tryToConnect uses the socket it has). A second one would replace the first on its side
    // and end what ran there, the buddy link with it. Any connection, not only the buddy's: the rule is eMule's for
    // every client, and a source on a connection it shares with an upload is what an incoming connection gives already.
    PeerConnection *open = m_core->connectedPeer(m_peer.userHash, m_peer.ip, m_peer.port);
    // [kad-616] r5 or one of ours that is still being made (another source started it a moment ago, an upload slot's
    // call, a Kad check): that one, or a turn on it. Two sources that start together dialled both before
    if (!open) open = m_core->connectingPeer(m_peer.userHash, m_peer.ip, m_peer.port);
    if (open) {
        // [kad-616] r4 another source of ours (another file of that client) asks on it: eMule asks a client for one file
        // at a time on its one socket. That one gives the connection up while it only waits in the client's queue
        // (yieldConnection); else this one waits its turn (tick asks again every 2 s, releaseConnection hands the
        // connection over when that source is done, paused or removed). Never a connection of its own while that
        // one is open: it would replace the other on the client's side
        if (open->downloadSink() && open->handshakeDone())
            if (auto *other = dynamic_cast<Ed2kRangeSource *>(open->downloadSink())) other->yieldConnection();
        if (!open->downloadSink()) {
            m_waitForConnection = false;
            setPhase(PConnecting);
            if (open->handshakeDone()) {
                attach(open);   // the hello is done: the file request follows at once
            } else {
                m_pc = open;    // told at the end of its hello (PeerConnection::finishHandshake), as a connection of its own
                open->setDownloadSink(this, this);
                m_adoptedBeforeHello = true;   // r6 not ours to close (releaseConnection)
            }
            return;
        }
        if (!m_waitForConnection || m_phase != PConnecting) {
            m_waitForConnection = true;
            setPhase(PConnecting);
        }
        return;
    }
    m_waitForConnection = false;
    PeerConnection *pc = m_core->connectPeer(m_peer, allowObf);
    if (!pc) { fail(MX_TT("connection limit")); return; }
    m_pc = pc;
    m_adoptedBeforeHello = false;
    pc->setDownloadSink(this, this);
    setPhase(PConnecting);
}

bool Ed2kRangeSource::matchesIncoming(const PeerInfo &info, quint32 ip) const
{
    if (m_peer.userHash.size() == 16) return info.userHash == m_peer.userHash;
    if (m_peer.isLowId()) return info.clientId == m_peer.lowId && (!m_peer.serverIp || info.serverIp == m_peer.serverIp);
    return ip == m_peer.ip && (info.tcpPort == m_peer.port || !info.tcpPort);
}

bool Ed2kRangeSource::wantsConnection() const
{
    if (m_pc && m_pc->isOpen()) return false;
    return m_phase == PWaitCallback || m_phase == PQueued || m_phase == PQueuedOffline || m_phase == PNoParts ||
           m_phase == PConnecting || m_phase == PIdle;
}

bool Ed2kRangeSource::waitsFor(const PeerConnection *pc) const
{
    return m_waitForConnection && m_phase == PConnecting && !m_pc && pc && matchesIncoming(pc->info(), pc->ip());
}

bool Ed2kRangeSource::waitsForClientOf(const PeerDescriptor &other) const
{
    if (!m_waitForConnection || m_phase != PConnecting || m_pc) return false;
    if (m_peer.userHash.size() == 16 && other.userHash.size() == 16) return m_peer.userHash == other.userHash;
    return m_peer.ip && m_peer.ip == other.ip && m_peer.port == other.port;
}

void Ed2kRangeSource::clientUnreachable(const QString &reason)
{
    m_waitForConnection = false;
    ++m_failedConnects;
    if (m_everQueued && m_failedConnects < 3) { scheduleReask(); setPhase(PQueuedOffline); return; }
    fail(MX_TT("connect failed: %1").maybe(reason));
}

void Ed2kRangeSource::yieldConnection()
{
    // only while nothing runs on the connection for it: queued by the client, or the client has nothing it needs. It
    // asks again at its re-ask time like a queued source whose connection closed (tick: connectNow)
    if (!m_pc || m_reqActive || m_aichPending || (m_phase != PQueued && m_phase != PNoParts)) return;   // [aich-616] its answer comes here
    m_pc->setDownloadSink(nullptr, nullptr);
    m_pc = nullptr;
    if (m_phase == PQueued) setPhase(PQueuedOffline);
}

void Ed2kRangeSource::attach(PeerConnection *pc)
{
    if (m_pc && m_pc != pc && m_pc->isOpen()) return;
    m_waitForConnection = false;   // [kad-616] r4
    m_adoptedBeforeHello = false;  // r6 through its hello: the usual rules (releaseConnection)
    m_pc = pc;
    pc->setDownloadSink(this, this);
    if (m_phase == PIdle) m_tick.start();
    peerReady(pc);
}

void Ed2kRangeSource::peerReady(PeerConnection *pc)
{
    if (pc != m_pc) return;
    m_failedConnects = 0;
    if (pc->obfuscated()) m_wasObfuscated = true;
    const PeerInfo &i = pc->info();
    m_software = i.software();
    if (m_peer.userHash.isEmpty()) m_peer.userHash = i.userHash;
    m_peerUdpPort = i.udpPort;
    m_peerUdpVersion = i.udpVersion;
    m_udpPending = false;
    quint8 co = 0;
    if (i.supportsCrypt) co |= 0x01;
    if (i.requestsCrypt) co |= 0x02;
    if (i.requiresCrypt) co |= 0x04;
    m_peer.cryptOptions = co;
    if (m_size > OLD_MAX_FILE_SIZE && !i.largeFiles) { fail(MX_TT("peer does not support large files")); return; }
    idleWithoutTransfer(pc);
    switch (m_phase) {
    case PQueued:
    case PQueuedOffline:
    case PNoParts:
        // the peer came to us: either it offers a slot (OP_ACCEPTUPLOADREQ follows) or answers a
        // re-ask we are due anyway
        setPhase(PQueued);
        if (m_clock.elapsed() >= m_nextReaskMs) sendFileRequest();
        break;
    case PDownloading:
        break;
    default:
        sendFileRequest();
        break;
    }
}

void Ed2kRangeSource::sendFileRequest()
{
    if (!m_pc) return;
    const PeerInfo &i = m_pc->info();
    m_gotName = m_gotStatus = false;
    setPhase(PFileRequest);
    DownloadCtx *d = m_core->download(m_downloadId);
    // [aich-616] every client that supports AICH is asked for its root, also when ours is trusted: only a client that
    // said the trusted root is asked for recovery data (eMule DownloadClient.cpp:386-391 and :471-478 ask always)
    const bool wantAich = i.aichVersion > 0 && d;
    const QString key = m_pc->peerKey();
    const bool wantSources = (i.sourceExchange2 || i.sourceExchange1Version > 1) &&
                             m_core->sourceExchangeAllowed(key, m_hashes.ed2k, m_complete);   // [share-ed2k] round 2 per client
    if (wantSources) m_core->noteSourceExchange(key, m_hashes.ed2k);
    const bool multi = i.multiPacket || i.extMultiPacket;
    if (multi) {
        // eMule sends the whole file request as one multi packet to clients that support it (aMule
        // even drops the connection on a stand-alone OP_REQUESTSOURCES2).
        Writer w;
        w.hash16(m_hashes.ed2k);
        if (i.extMultiPacket) w.u64(quint64(m_size));
        w.u8(OP_REQUESTFILENAME);
        if (i.extendedRequestsVersion > 0) w.bytes(m_core->partStatus(m_hashes.ed2k, m_size));   // our verified parts
        if (i.extendedRequestsVersion > 1) w.u16(0);      // complete sources we know
        if (m_size > PARTSIZE) w.u8(OP_SETREQFILEID);
        if (wantSources) {
            if (i.sourceExchange2) w.u8(OP_REQUESTSOURCES2).u8(SOURCEEXCHANGE2_VERSION).u16(0);
            else w.u8(OP_REQUESTSOURCES);
        }
        if (wantAich) w.u8(OP_AICHFILEHASHREQ);
        m_pc->send(PROT_EMULE, i.extMultiPacket ? OP_MULTIPACKET_EXT : OP_MULTIPACKET, w.data());
        return;
    }
    Writer w;
    w.hash16(m_hashes.ed2k);
    if (i.extendedRequestsVersion > 0) w.bytes(m_core->partStatus(m_hashes.ed2k, m_size));
    if (i.extendedRequestsVersion > 1) w.u16(0);
    m_pc->send(PROT_EDONKEY, OP_REQUESTFILENAME, w.data());
    if (m_size > PARTSIZE) {
        Writer s2; s2.hash16(m_hashes.ed2k);
        m_pc->send(PROT_EDONKEY, OP_SETREQFILEID, s2.data());
    }
    if (wantAich) { Writer a2; a2.hash16(m_hashes.ed2k); m_pc->send(PROT_EMULE, OP_AICHFILEHASHREQ, a2.data()); }
    if (wantSources) {
        if (i.sourceExchange2) {
            Writer x; x.u8(SOURCEEXCHANGE2_VERSION).u16(0).hash16(m_hashes.ed2k);
            m_pc->send(PROT_EMULE, OP_REQUESTSOURCES2, x.data());
        } else {
            Writer x; x.hash16(m_hashes.ed2k);
            m_pc->send(PROT_EMULE, OP_REQUESTSOURCES, x.data());
        }
    }
}

void Ed2kRangeSource::afterFileInfo()
{
    if (!m_gotName) return;
    if (m_size > PARTSIZE && !m_gotStatus) return;
    if (m_available.isEmpty()) {
        m_everQueued = true;
        scheduleReask();
        setPhase(PNoParts);
        return;
    }
    if (m_size >= PARTSIZE && !m_core->hashsetKnown(m_hashes.ed2k)) {
        setPhase(PHashset);
        Writer w; w.hash16(m_hashes.ed2k);
        m_pc->send(PROT_EDONKEY, OP_HASHSETREQUEST, w.data());
        return;
    }
    sendStartUpload();
}

void Ed2kRangeSource::sendStartUpload()
{
    if (!m_pc) return;
    setPhase(PUploadRequest);
    Writer w; w.hash16(m_hashes.ed2k);
    m_pc->send(PROT_EDONKEY, OP_STARTUPLOADREQ, w.data());
    m_core->noteAsk(m_pc->peerKey(), m_hashes.ed2k);
    m_core->noteAsk(m_peer.key(), m_hashes.ed2k);
}

void Ed2kRangeSource::scheduleReask()
{
    m_nextReaskMs = m_clock.elapsed() + FILEREASKTIME_MS;
}

void Ed2kRangeSource::handleFileStatus(Reader &r)
{
    const quint16 count = r.u16();
    if (!r.ok()) return;
    const int parts = dataPartCount(m_size);
    QList<bool> have;
    if (count == 0) {
        m_complete = true;
        for (int k = 0; k < parts; ++k) have.append(true);
    } else {
        if (count != ed2kPartCount(m_size) && count != parts) { fail(MX_TT("part count mismatch")); return; }
        const QByteArray bits = r.bytes((count + 7) / 8);
        if (!r.ok()) { fail(MX_TT("truncated part status")); return; }
        for (int k = 0; k < parts; ++k) have.append((quint8(bits[k / 8]) >> (k % 8)) & 1);
        m_complete = !have.contains(false);
    }
    m_available = m_complete ? QList<QPair<qint64, qint64>>{{0, m_size}} : rangesFromParts(have, m_size);
    m_gotStatus = true;
    emit availabilityChanged();
}

void Ed2kRangeSource::handleAnswerSources(const Packet &p)
{
    Reader r(p.payload);
    quint8 version = 0;
    if (p.opcode == OP_ANSWERSOURCES2) version = r.u8();
    const QByteArray hash = r.hash16();
    if (!r.ok() || hash != m_hashes.ed2k) return;
    const quint16 count = r.u16();
    const qint64 rest = r.remaining();
    if (p.opcode == OP_ANSWERSOURCES) {
        // SX1: version inferred from the record size
        if (count && rest == qint64(count) * 12) version = 1;
        else if (count && rest == qint64(count) * 28) version = 3;
        else if (count && rest == qint64(count) * 29) version = 4;
        else return;
    }
    const int rec = version == 1 ? 12 : (version <= 3 ? 28 : 29);
    if (version == 0 || version > 4 || qint64(count) * rec != rest || count > 500) return;
    QList<PeerDescriptor> list;
    for (int k = 0; k < count; ++k) {
        PeerDescriptor d;
        const quint32 id = r.u32();
        d.port = r.u16();
        d.serverIp = r.u32();
        d.serverPort = r.u16();
        if (version >= 2) d.userHash = r.hash16();
        if (version >= 4) d.cryptOptions = r.u8() & 0x7F;
        // v3+ carry "hybrid" IDs (byte-swapped IP) for HighIDs
        const quint32 ed2kId = version >= 3 && !isLowId(id) ? qbswap(id) : id;
        if (isLowId(ed2kId)) { d.lowId = ed2kId; }
        else d.ip = ed2kId;
        d.fileHash = hash;
        if (d.isValid()) list.append(d);
    }
    if (!list.isEmpty()) m_core->addSources(hash, list, QStringLiteral("source exchange"));
}

void Ed2kRangeSource::peerPacket(PeerConnection *pc, const Packet &p)
{
    if (pc != m_pc) return;
    Reader r(p.payload);
    if (p.proto == PROT_EDONKEY) {
        switch (p.opcode) {
        case OP_REQFILENAMEANSWER: {
            const QByteArray h = r.hash16();
            const QString name = r.str16(1024);
            if (!r.ok() || h != m_hashes.ed2k) return;
            m_remoteName = name;
            m_gotName = true;
            if (m_size <= PARTSIZE) {
                m_complete = true;
                m_available = {{0, m_size}};
                m_gotStatus = true;
                emit availabilityChanged();
            }
            if (m_phase == PFileRequest) afterFileInfo();
            return;
        }
        case OP_FILESTATUS: {
            const QByteArray h = r.hash16();
            if (!r.ok() || h != m_hashes.ed2k) return;
            handleFileStatus(r);
            if (m_phase == PFileRequest) afterFileInfo();
            return;
        }
        case OP_FILEREQANSNOFIL: {
            const QByteArray h = r.hash16();
            if (h == m_hashes.ed2k) fail(MX_TT("file not shared by peer"));
            return;
        }
        case OP_HASHSETANSWER: {
            const QByteArray h = r.hash16();
            const quint16 n = r.u16();
            if (!r.ok() || h != m_hashes.ed2k || n > 30000) return;
            QList<QByteArray> parts;
            for (int k = 0; k < n && r.ok(); ++k) parts.append(r.hash16());
            if (!r.ok()) return;
            if (verifyHashset(m_hashes.ed2k, m_size, parts)) {
                m_core->learnHashset(m_hashes.ed2k, parts);
            } else {
                m_core->log(QStringLiteral("bad hashset from %1 (%2 hashes), ignored").arg(userText(pc->describe()), QString::number(n)));
            }
            if (m_phase == PHashset) sendStartUpload();
            return;
        }
        case OP_QUEUERANK: {
            const quint32 rank = r.u32();
            if (!r.ok()) return;
            m_rank = int(qMin<quint32>(rank, 1000000));
            m_everQueued = true;
            scheduleReask();
            if (m_phase != PDownloading) setPhase(PQueued);
            return;
        }
        case OP_ACCEPTUPLOADREQ: {
            if (m_phase == PClosed || m_phase == PFailed) { pc->send(PROT_EDONKEY, OP_CANCELTRANSFER); return; }
            m_rank = 0;
            m_lastDataMs = m_idleSinceMs = m_clock.elapsed();
            pc->setIdleTimeoutMs(kDownloadTimeoutMs + 20000);
            setPhase(PDownloading);
            m_core->log(QStringLiteral("upload slot from %1").arg(userText(pc->describe())));
            return;
        }
        case OP_OUTOFPARTREQS: {
            if (m_reqActive) finishRequest(false, MX_TR("peer ended the upload session"));
            m_everQueued = true;
            scheduleReask();
            setPhase(PQueued);
            idleWithoutTransfer(pc);
            return;
        }
        case OP_SENDINGPART: {
            const QByteArray h = r.hash16();
            const qint64 s = r.u32(), e = r.u32();
            if (!r.ok() || h != m_hashes.ed2k) return;
            onData(s, e, r.rest());
            return;
        }
        default: return;
        }
    }
    switch (p.opcode) {
    case OP_QUEUERANKING: {
        const quint16 rank = r.u16();
        if (!r.ok()) return;
        m_rank = rank;
        m_everQueued = true;
        scheduleReask();
        if (m_phase != PDownloading) setPhase(PQueued);
        return;
    }
    case OP_SENDINGPART_I64: {
        const QByteArray h = r.hash16();
        const qint64 s = qint64(r.u64()), e = qint64(r.u64());
        if (!r.ok() || h != m_hashes.ed2k) return;
        onData(s, e, r.rest());
        return;
    }
    case OP_COMPRESSEDPART:
    case OP_COMPRESSEDPART_I64: {
        const QByteArray h = r.hash16();
        const qint64 s = p.opcode == OP_COMPRESSEDPART_I64 ? qint64(r.u64()) : qint64(r.u32());
        const quint32 total = r.u32();
        if (!r.ok() || h != m_hashes.ed2k) return;
        onCompressed(s, total, r.rest());
        return;
    }
    case OP_ANSWERSOURCES:
    case OP_ANSWERSOURCES2:
        handleAnswerSources(p);
        return;
    case OP_AICHFILEHASHANS: {
        const QByteArray h = r.hash16();
        const QByteArray aich = r.bytes(20);
        if (r.ok() && h == m_hashes.ed2k) {
            m_remoteAich = aich;   // [aich-616]
            m_core->learnAich(h, aich, pc->ip());
        }
        return;
    }
    case OP_AICHANSWER:
        handleAichAnswer(p);
        return;
    case OP_MULTIPACKETANSWER: {
        const QByteArray h = r.hash16();
        if (!r.ok() || h != m_hashes.ed2k) return;
        while (r.remaining() > 0) {
            const quint8 sub = r.u8();
            if (sub == OP_REQFILENAMEANSWER) {
                m_remoteName = r.str16(1024);
                m_gotName = r.ok();
                if (m_size <= PARTSIZE && m_gotName) { m_complete = true; m_available = {{0, m_size}}; m_gotStatus = true; emit availabilityChanged(); }
            } else if (sub == OP_FILESTATUS) {
                handleFileStatus(r);
            } else if (sub == OP_AICHFILEHASHANS) {
                const QByteArray aich = r.bytes(20);
                if (r.ok()) {
                    m_remoteAich = aich;   // [aich-616]
                    m_core->learnAich(h, aich, pc->ip());
                }
            } else break;
            if (!r.ok()) break;
        }
        if (m_phase == PFileRequest) afterFileInfo();
        return;
    }
    default:
        return;
    }
}

void Ed2kRangeSource::peerClosed(PeerConnection *pc, const QString &reason)
{
    if (pc != m_pc) return;
    m_pc = nullptr;
    m_adoptedBeforeHello = false;
    if (m_aichPending) aichAskFailed(QStringLiteral("the connection closed"));   // [aich-616] eMule BaseClient.cpp:1232
    const bool handshook = pc->handshakeDone();
    if (m_reqActive) finishRequest(false, MX_TR("connection lost: %1").arg(maybeProgramText(reason)));
    switch (m_phase) {
    case PConnecting:
        if (!handshook) {
            ++m_failedConnects;
            if (pc->triedObfuscation() && !m_triedPlain && !(m_peer.cryptOptions & 0x04) && !m_core->cryptRequired()) {
                // obfuscated connect failed: eMule peers that cannot decrypt just drop us, retry plain once
                m_triedPlain = true;
                // [kad-616] meanwhile connected with it otherwise: that connection, or its turn on it (see connectNow)
                if (m_core->connectedPeer(m_peer.userHash, m_peer.ip, m_peer.port)
                    || m_core->connectingPeer(m_peer.userHash, m_peer.ip, m_peer.port)) {   // [kad-616] r5
                    connectNow(false);
                    return;
                }
                PeerConnection *np = m_core->connectPeer(m_peer, false);
                if (np) { m_pc = np; np->setDownloadSink(this, this); setPhase(PConnecting); return; }
            }
            // [kad-616] r6 the client could not be reached (refused, timed out, hung up before the hello): its other files'
            // sources, waiting for this connection, end with it, as eMule's one client object for all its files does.
            // Before, each dialled in turn when the one before had failed: 5 files from a stale address took about 4
            // minutes. Not when this source was closed by us (paused, removed): releaseConnection, not here, and then one
            // of them dials (tick). The plain retry above is made once, by this source, for the client
            QList<QPointer<Ed2kRangeSource>> waiting;   // a failed source may be removed before the next is told
            for (Ed2kRangeSource *w : m_core->sourcesWaitingForClientOf(this)) waiting << w;
            if (m_everQueued && m_failedConnects < 3) { scheduleReask(); setPhase(PQueuedOffline); }
            else fail(MX_TT("connect failed: %1").maybe(reason));
            for (const QPointer<Ed2kRangeSource> &w : std::as_const(waiting)) if (w) w->clientUnreachable(reason);
            return;
        }
        Q_FALLTHROUGH();
    case PFileRequest:
    case PHashset:
    case PUploadRequest:
        if (m_everQueued) { scheduleReask(); setPhase(PQueuedOffline); }
        else fail(MX_TT("disconnected during request: %1").maybe(reason));
        return;
    case PQueued:
    case PNoParts:
        setPhase(m_phase == PNoParts ? PNoParts : PQueuedOffline);
        return;
    case PDownloading:
        m_everQueued = true;
        scheduleReask();
        setPhase(PQueuedOffline);
        return;
    default:
        return;
    }
}

void Ed2kRangeSource::request(qint64 offset, qint64 length)
{
    if (m_phase != PDownloading || !m_pc || m_reqActive) {
        QMetaObject::invokeMethod(this, [this, offset, length] {
            emit requestFinished(offset, length, false, MX_TR("source not ready"));
        }, Qt::QueuedConnection);
        return;
    }
    if (offset < 0 || length <= 0 || offset + length > m_size) {
        QMetaObject::invokeMethod(this, [this, offset, length] {
            emit requestFinished(offset, length, false, MX_TR("range outside file"));
        }, Qt::QueuedConnection);
        return;
    }
    resetBlocks();
    m_reqActive = true;
    m_reqOffset = offset;
    m_reqLength = length;
    for (const Range &b : planBlocks(offset, length, m_size)) {
        Block blk;
        blk.start = b.first;
        blk.end = b.second;
        m_blocks.append(blk);
    }
    m_lastDataMs = m_clock.elapsed();
    updateState();
    sendBlockRequests();
}

void Ed2kRangeSource::sendBlockRequests()
{
    if (!m_pc || !m_reqActive) return;
    // eMule style: always (re)send the up-to-3 oldest unfinished blocks; the uploader ignores
    // duplicates of blocks it already queued.
    QList<int> pick;
    bool anyNew = false;
    for (int k = 0; k < m_blocks.size() && pick.size() < 3; ++k) {
        if (m_blocks[k].done) continue;
        pick.append(k);
        if (!m_blocks[k].requested) anyNew = true;
    }
    if (pick.isEmpty() || !anyNew) return;
    bool large = false;
    for (int k : pick) if (m_blocks[k].end > 0xFFFFFFFFLL) large = true;
    Writer w;
    w.hash16(m_hashes.ed2k);
    for (int pass = 0; pass < 2; ++pass) {
        for (int slot = 0; slot < 3; ++slot) {
            qint64 v = 0;
            if (slot < pick.size()) v = pass == 0 ? m_blocks[pick[slot]].start : m_blocks[pick[slot]].end;
            if (large) w.u64(quint64(v)); else w.u32(quint32(v));
        }
    }
    for (int k : pick) m_blocks[k].requested = true;
    if (large) m_pc->send(PROT_EMULE, OP_REQUESTPARTS_I64, w.data());
    else m_pc->send(PROT_EDONKEY, OP_REQUESTPARTS, w.data());
}

void Ed2kRangeSource::onData(qint64 start, qint64 end, const QByteArray &data)
{
    if (!m_reqActive) return;
    if (end <= start || end - start != data.size()) { m_core->log(QStringLiteral("corrupt data block from %1").arg(m_pc ? userText(m_pc->describe()) : QString())); return; }
    m_lastDataMs = m_clock.elapsed();
    for (Block &b : m_blocks) {
        if (start < b.start || start >= b.end || b.done || b.z) continue;
        if (end > b.end) return;                         // straddles our block: ignore
        const qint64 expect = b.start + b.got;
        if (start > expect) return;                      // gap: not supported, block will be re-requested
        const qint64 skip = expect - start;              // overlap with what we have
        if (skip >= data.size()) return;
        b.buf.append(data.constData() + skip, data.size() - skip);
        b.got += data.size() - skip;
        m_bytesReceived += data.size() - skip;
        if (b.got == b.end - b.start) b.done = true;
        break;
    }
    flushEmits();
}

void Ed2kRangeSource::freeZ(Block &b)
{
    if (b.z) { inflateEnd(b.z); delete b.z; b.z = nullptr; }
}

void Ed2kRangeSource::onCompressed(qint64 blockStart, quint32 total, const QByteArray &data)
{
    if (!m_reqActive) return;
    m_lastDataMs = m_clock.elapsed();
    for (Block &b : m_blocks) {
        if (b.start != blockStart || b.done) continue;
        if (!b.z) {
            if (b.got != 0 || total == 0 || total > 4 * EMBLOCKSIZE) return;
            b.z = new z_stream{};
            if (inflateInit(b.z) != Z_OK) { delete b.z; b.z = nullptr; return; }
            b.zTotal = total;
            b.zGot = 0;
        }
        if (total != b.zTotal || b.zGot + quint32(data.size()) > b.zTotal) {
            // inconsistent stream: restart this block
            freeZ(b); b.buf.clear(); b.got = 0; b.emitted = 0; b.requested = false;
            return;
        }
        b.zGot += quint32(data.size());
        b.z->next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.constData()));
        b.z->avail_in = uInt(data.size());
        const qint64 want = b.end - b.start;
        char out[32768];
        int rc = Z_OK;
        while (b.z->avail_in > 0 || rc == Z_OK) {
            b.z->next_out = reinterpret_cast<Bytef *>(out);
            b.z->avail_out = sizeof(out);
            rc = inflate(b.z, Z_NO_FLUSH);
            const qint64 produced = qint64(sizeof(out) - b.z->avail_out);
            if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) break;
            if (b.got + produced > want) { rc = Z_DATA_ERROR; break; }
            b.buf.append(out, produced);
            b.got += produced;
            m_bytesReceived += produced;
            if (rc == Z_STREAM_END || produced == 0) break;
        }
        if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
            m_core->log(QStringLiteral("zlib error %1 in block %2 from %3").arg(rc).arg(b.start).arg(m_pc ? userText(m_pc->describe()) : QString()));
            freeZ(b); b.buf.clear(); b.got = 0; b.emitted = 0; b.requested = false;
            return;
        }
        if (b.got == want) { b.done = true; freeZ(b); }
        else if (b.zGot == b.zTotal) {
            // stream ended short: re-request
            freeZ(b); b.buf.clear(); b.got = 0; b.emitted = 0; b.requested = false;
        }
        break;
    }
    flushEmits();
}

void Ed2kRangeSource::flushEmits()
{
    QPointer<Ed2kRangeSource> self(this);
    for (Block &b : m_blocks) {
        if (!b.buf.isEmpty()) {
#ifdef MX_TEST_HOOKS
            QByteArray chunk = b.buf;
            testCorruptOnce("MX_TEST_ED2K_CORRUPT_DOWN", b.start + b.emitted, chunk);   // [aich-616]
#else
            const QByteArray chunk = b.buf;
#endif
            const qint64 at = b.start + b.emitted;
            b.emitted += chunk.size();
            b.buf.clear();
            emit data(at, chunk);
            if (!self || !m_reqActive) return;
        }
        if (!b.done) break;   // later blocks wait until this one is complete (in-order delivery)
    }
    bool all = true;
    for (const Block &b : m_blocks) if (!b.done || !b.buf.isEmpty()) { all = false; break; }
    if (all) { finishRequest(true, QString()); return; }
    sendBlockRequests();
}

void Ed2kRangeSource::finishRequest(bool ok, const QString &error)
{
    if (!m_reqActive) return;
    m_reqActive = false;
    const qint64 off = m_reqOffset, len = m_reqLength;
    resetBlocks();
    m_idleSinceMs = m_clock.elapsed();
    updateState();
    emit requestFinished(off, len, ok, error);
}

void Ed2kRangeSource::resetBlocks()
{
    for (Block &b : m_blocks) freeZ(b);
    m_blocks.clear();
}

void Ed2kRangeSource::cancelRequests()
{
    if (!m_reqActive) return;
    m_reqActive = false;
    resetBlocks();
    m_idleSinceMs = m_clock.elapsed();
    updateState();
}

void Ed2kRangeSource::releaseConnection(const QString &why)
{
    if (!m_pc) return;
    if (m_aichPending) aichAskFailed(QStringLiteral("the source let its connection go"));   // [aich-616]
    PeerConnection *pc = m_pc;
    m_pc = nullptr;
    pc->setDownloadSink(nullptr, nullptr);
    // [kad-616] r6 a connection somebody else started (our Kad buddy connect, a Kad firewall check, the call to a queued
    // client whose slot came) and that this source took while it was still in its hello: left as it was found. Its
    // starter still waits for its hello (each keeps its own handlers on it); one nobody wants after the hello ends by
    // the idle timeout of a new connection (45 s, PeerConnection), or by its hello timeout before that. Before, it was
    // closed here (no upload, no keep, no queued client yet before the hello): the buddy connect and the firewall check
    // were lost, and the upload side forgot the queued client (UploadManager::peerClosed). A connection the source
    // dialled itself is closed as before, and one through its hello follows the rules below
    const bool adopted = m_adoptedBeforeHello;
    m_adoptedBeforeHello = false;
    if (adopted && !pc->handshakeDone()) return;
    // [kad-616] r4 another source of ours waits for this connection (another file of that client): its turn now
    if (pc->isOpen() && pc->handshakeDone())
        if (Ed2kRangeSource *next = m_core->sourceWaitingFor(pc)) { next->attach(pc); return; }
    // [kad-616] the Kad buddy link stays. r4: so does a connection a client waits on in our upload queue (the way to its
    // slot; a LowID client has no other): it ends by the idle timeout like any connection without a transfer
    if (!pc->uploadRole && !pc->keptOpen() && !m_core->uploads()->queuedOn(pc)) pc->close(why);
}

void Ed2kRangeSource::idleWithoutTransfer(PeerConnection *pc)
{
    // [kad-616] r4 45 s, not while an upload runs on the connection (it has 2 minutes): a source on a connection it
    // shares with an upload must not shorten the upload's timeout
    if (!pc->uploadRole) pc->setIdleTimeoutMs(45000);
}

void Ed2kRangeSource::setCloseReason(const QString &code, const QString &text)
{
    Q_UNUSED(text)
    // pause, remove, and the program closing: the user's own stops ("dropped", "banned", "done" are the engine's)
    m_userStop = code == QLatin1String("paused") || code == QLatin1String("cancelled") || code == QLatin1String("quit");
}

void Ed2kRangeSource::close()
{
    if (m_phase == PClosed) return;
    m_tick.stop();
    if (m_pc && m_phase == PDownloading) m_pc->send(PROT_EDONKEY, OP_CANCELTRANSFER);
    if (m_phase == PDownloading && m_userStop) m_core->noteUserStop(m_peer.key(), m_hashes.ed2k);
    m_reqActive = false;
    resetBlocks();
    releaseConnection(MX_TR("source closed"));
    setPhase(PClosed);
}

bool Ed2kRangeSource::udpReaskPossible() const
{
    // eMule: only HighID peers with client UDP, only while we can be reached (a firewalled
    // downloader must re-ask over TCP to be able to take the slot), no source exchange due
    if (!m_core->caps().udpPort || !m_peerUdpPort || !m_peerUdpVersion || m_udpFails >= 3) return false;
    if (m_peer.isLowId() || m_peer.needsKadCallback() || !m_peer.ip) return false;
    if (!m_core->canAcceptIncoming()) return false;
    if (m_core->sourceExchangeAllowed(m_pc ? m_pc->peerKey() : m_peer.key(), m_hashes.ed2k, m_complete)) return false;
    return true;
}

void Ed2kRangeSource::sendUdpReask()
{
    Writer w(24);
    w.hash16(m_hashes.ed2k);
    if (m_peerUdpVersion > 3) w.bytes(m_core->partStatus(m_hashes.ed2k, m_size));   // our verified parts
    if (m_peerUdpVersion > 2) w.u16(0);   // complete sources we know
    const bool obf = (m_peer.cryptOptions & 0x01) && m_peer.userHash.size() == 16;
    if (!m_core->sendClientUdp(m_peer.ip, m_peerUdpPort, OP_REASKFILEPING, w.data(), obf ? m_peer.userHash : QByteArray())) {
        connectNow(!m_triedPlain);
        return;
    }
    m_udpPending = true;
    m_udpSentMs = m_clock.elapsed();
    ++m_udpReasks;
}

void Ed2kRangeSource::udpAnswer(quint8 opcode, const QByteArray &payload)
{
    m_udpPending = false;
    if (opcode == OP_FILENOTFOUND) { fail(MX_TT("file not shared by peer (UDP)")); return; }
    m_core->noteAsk(m_peer.key(), m_hashes.ed2k);
    m_everQueued = true;
    scheduleReask();
    if (opcode == OP_QUEUEFULL) {
        m_rank = 0;
        setPhase(PQueuedOffline, MX_TT("Queue full"));
        return;
    }
    Reader r(payload);
    if (m_peerUdpVersion > 3) {
        const int before = int(m_available.size());
        handleFileStatus(r);
        if (m_phase == PFailed) return;
        Q_UNUSED(before)
    }
    const quint16 rank = r.u16();
    if (r.ok()) m_rank = rank;
    setPhase(m_available.isEmpty() && m_gotStatus ? PNoParts : PQueuedOffline);
}

void Ed2kRangeSource::fail(const mx::TypedText &whyTyped)
{
    const QString why = whyTyped.english();
    if (m_reqActive) finishRequest(false, why);
    m_core->log(QStringLiteral("source %1: %2").arg(userText(m_peer.key()), why)
);
    releaseConnection(why);
    setPhase(PFailed, whyTyped);
}

void Ed2kRangeSource::tick()
{
    const qint64 now = m_clock.elapsed();
    if (m_aichPending && now - m_aichAskedMs > s_aichAnswerMs) aichAskFailed(QStringLiteral("no answer in time"));   // [aich-616]
    switch (m_phase) {
    case PWaitCallback:
        if (now - m_phaseSinceMs > kCallbackTimeoutMs) fail(MX_TT("no callback from LowID peer"));
        break;
    case PFileRequest:
    case PHashset:
    case PUploadRequest:
        if (now - m_phaseSinceMs > kPhaseTimeoutMs) {
            if (m_phase == PHashset) { sendStartUpload(); break; }   // continue without hashset
            fail(MX_TT("peer does not answer"));
        }
        break;
    case PConnecting:
        // [kad-616] r4 waiting for the connection another source of ours holds (connectNow): asked again; it takes the
        // connection when it is free, or connects as usual when no connection with that client is open any more
        if (m_waitForConnection && !m_pc) connectNow(!m_triedPlain);
        break;
    case PQueued:
    case PQueuedOffline:
    case PNoParts:
        if (now >= m_nextReaskMs && m_nextReaskMs > 0) {
            const qint64 since = m_core->msSinceAsk(m_peer.key(), m_hashes.ed2k);
            if (since >= 0 && since < FILEREASKTIME_MS) { m_nextReaskMs = now + (FILEREASKTIME_MS - since); break; }
            if (m_pc && m_pc->isOpen() && m_pc->handshakeDone()) sendFileRequest();
            else if (!m_udpPending && udpReaskPossible()) sendUdpReask();
            else if (!m_udpPending) connectNow(!m_triedPlain);
        }
        if (m_udpPending && now - m_udpSentMs > 20000) {
            // no UDP answer: count the failure and re-ask over TCP
            m_udpPending = false;
            ++m_udpFails;
            connectNow(!m_triedPlain);
        }
        break;
    case PDownloading:
        if (m_reqActive && now - m_lastDataMs > kDownloadTimeoutMs) {
            finishRequest(false, MX_TR("download timeout"));
            if (m_pc) m_pc->send(PROT_EDONKEY, OP_CANCELTRANSFER);
            m_everQueued = true;
            scheduleReask();
            releaseConnection(MX_TR("download timeout"));
            setPhase(PQueuedOffline);
        } else if (!m_reqActive && now - m_idleSinceMs > kReadyIdleMs) {
            if (m_pc) m_pc->send(PROT_EDONKEY, OP_CANCELTRANSFER);
            m_everQueued = true;
            scheduleReask();
            setPhase(PQueued);
            if (m_pc) idleWithoutTransfer(m_pc);
        }
        break;
    default:
        break;
    }
}

// [aich-616] eMule PartFile.cpp:6113 (RequestAICHRecovery) asks only a client that supports AICH, said the trusted root
// for the file (GetReqFileAICHHash) and has no AICH request pending. eMule connects to it if needed
// (SafeConnectAndSendPacket); here only a client we are connected with now is asked
bool Ed2kRangeSource::canAskAichRecovery(const QByteArray &root) const
{
    return m_pc && m_pc->isOpen() && m_pc->handshakeDone() && m_pc->info().aichVersion > 0 && root.size() == 20
           && m_remoteAich == root && !m_aichPending && m_phase != PClosed && m_phase != PFailed && m_size > EMBLOCKSIZE;
}

// [aich-616] r2 the root it said for the file (OP_AICHFILEHASHANS), kept after a disconnect
bool Ed2kRangeSource::aichRootSaid(const QByteArray &root) const
{
    return root.size() == 20 && m_remoteAich == root;
}

// [aich-616] OP_AICHREQUEST as eMule sends it (DownloadClient.cpp:2312 SendAICHRequest): <file hash 16><part u16><root 20>
bool Ed2kRangeSource::askAichRecovery(qint64 part, const QByteArray &root)
{
    if (!canAskAichRecovery(root) || part < 0 || part > 0xFFFF || part * PARTSIZE >= m_size) return false;
    Writer w;
    w.hash16(m_hashes.ed2k).u16(quint16(part)).bytes(root);
    m_pc->send(PROT_EMULE, OP_AICHREQUEST, w.data());
    m_aichPending = true;
    m_aichAsked = true;   // [aich-616] r3
    m_aichPart = quint16(part);
    m_aichRoot = root;
    m_aichAskedMs = m_clock.elapsed();
    if (!m_tick.isActive()) m_tick.start();
    m_core->log(QStringLiteral("file %1: AICH recovery data of part %2 asked of %3")
                    .arg(shortHash(m_hashes.ed2k), QString::number(part), userText(m_pc->describe())));
    return true;
}

void Ed2kRangeSource::aichAskFailed(const QString &why)
{
    if (!m_aichPending) return;
    m_aichPending = false;
    m_core->log(QStringLiteral("file %1: no AICH recovery data of part %2: %3").arg(shortHash(m_hashes.ed2k), QString::number(m_aichPart), why));
    const qint64 part = m_aichPart;
    QMetaObject::invokeMethod(this, [this, part] { emit hashSetReceived(aichRecoveryKind(), part, {}); }, Qt::QueuedConnection);
}

// [aich-616] eMule DownloadClient.cpp:2331 ProcessAICHAnswer, SHAHashSet.cpp:669 ReadRecoveryData. "Not available" is the
// file hash alone (16 bytes or less). Else <file hash 16><part u16><root 20>, then <count u16>(<ident u16><hash 20>)*,
// and when that count is 0 <count u16>(<ident u32><hash 20>)*. The answer must name the file, the part and the root we
// asked with; at most AichHasher::kMaxRecoveryHashes entries, and the bytes must be there before anything is kept.
// The entries go to the engine unchecked otherwise: it checks them against the root it trusts. eMule drops the
// connection on an answer it did not ask for; here it is ignored
// [aich-616] r2 an OP_AICHANSWER we did not ask for (none pending, or it names another file: a late answer for another
// download's source on the same connection must not fail our ask): ignored, logged once per source; at
// kAichUnaskedClose on one connection the connection is closed, as eMule does at the first (DownloadClient.cpp:2335).
// [aich-616] r3 not a connection kept open on purpose (a Kad buddy link) or one an upload or a transfer of ours runs on:
// there the answers are only ignored. The count starts again when an ask of ours is answered
void Ed2kRangeSource::aichUnasked(const QByteArray &fileHash)
{
    if (m_aichUnaskedOn != m_pc.data()) {
        m_aichUnaskedOn = m_pc.data();
        m_aichUnasked = 0;
    }
    ++m_aichUnasked;
    if (!m_aichUnaskedLogged) {
        m_aichUnaskedLogged = true;
        m_core->log(QStringLiteral("file %1: an AICH answer nobody asked for ignored (for file %2; more are counted, not logged)")
                        .arg(shortHash(m_hashes.ed2k), shortHash(fileHash)));
    }
    if (m_aichUnasked >= kAichUnaskedClose && m_pc && (m_pc->keptOpen() || m_pc->uploadRole || m_phase == PDownloading)) {
        if (!m_aichInUseLogged) {
            m_aichInUseLogged = true;
            m_core->log(QStringLiteral("file %1: AICH answers nobody asked for are ignored, the connection is kept open or in use")
                            .arg(shortHash(m_hashes.ed2k)));
        }
        return;
    }
    if (m_aichUnasked >= kAichUnaskedClose && m_pc) {
        m_core->log(QStringLiteral("file %1: %2 AICH answers nobody asked for: the connection is closed")
                        .arg(shortHash(m_hashes.ed2k), QString::number(m_aichUnasked)));
        m_pc->close(QStringLiteral("AICH answers nobody asked for"));
    }
}

void Ed2kRangeSource::handleAichAnswer(const Packet &p)
{
    Reader r(p.payload);
    const QByteArray h = r.hash16();
    if (!r.ok() || h != m_hashes.ed2k) {
        aichUnasked(h);
        return;
    }
    const quint16 part = p.payload.size() > 16 ? r.u16() : 0;
    const QByteArray root = p.payload.size() > 16 ? r.bytes(20) : QByteArray();
    if (!m_aichPending) {
        // [aich-616] r3 our file, and the part and root we asked last (or "none" after an ask): a late answer to an ask that
        // ran out of time, not an unasked one. Ignored (the engine has asked another meanwhile), not counted
        if (m_aichAsked && (p.payload.size() <= 16 || (r.ok() && part == m_aichPart && root == m_aichRoot))) {
            if (!m_aichLateLogged) {
                m_aichLateLogged = true;
                m_core->log(QStringLiteral("file %1: a late AICH answer for part %2 ignored").arg(shortHash(m_hashes.ed2k), QString::number(m_aichPart)));
            }
            return;
        }
        aichUnasked(h);
        return;
    }
    m_aichUnasked = 0;   // [aich-616] r3 an ask of ours is answered
    if (p.payload.size() <= 16) { aichAskFailed(QStringLiteral("it has none")); return; }
    if (!r.ok() || part != m_aichPart || root != m_aichRoot) {
        aichAskFailed(QStringLiteral("the answer is for another part or root"));
        return;
    }
    const int maxN = mx::hash::AichHasher::kMaxRecoveryHashes;
    QList<QByteArray> entries;
    int n = r.u16();
    int width = 2;
    if (r.ok() && n == 0 && r.remaining() >= 2) {
        n = r.u16();
        width = 4;
    }
    if (!r.ok() || n == 0 || n > maxN || r.remaining() < qsizetype(n) * (width + 20)) {
        aichAskFailed(QStringLiteral("the answer is malformed (%1 entries, %2 bytes)").arg(n).arg(p.payload.size()));
        return;
    }
    entries.reserve(n);
    for (int k = 0; k < n; ++k) {
        const quint32 ident = width == 2 ? r.u16() : r.u32();
        QByteArray e(4, '\0');
        qToBigEndian<quint32>(ident, e.data());
        e += r.bytes(20);
        entries << e;
    }
    if (!r.ok()) { aichAskFailed(QStringLiteral("the answer is malformed")); return; }
    m_aichPending = false;
    m_core->log(QStringLiteral("file %1: AICH recovery data of part %2 came (%3 hashes)").arg(shortHash(m_hashes.ed2k), QString::number(part), QString::number(n)));
    QMetaObject::invokeMethod(this, [this, part, entries] { emit hashSetReceived(aichRecoveryKind(), part, entries); }, Qt::QueuedConnection);
}

} // namespace mx::ed2k

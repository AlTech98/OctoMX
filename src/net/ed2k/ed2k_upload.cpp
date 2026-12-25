// SPDX-License-Identifier: GPL-3.0-or-later
// Parts of this file are adapted from eMule 0.50a (Copyright (C) the eMule team,
// https://www.emule-project.net; ClientUDPSocket.cpp), GPL-2.0-or-later;
// this file is distributed under GPL-3.0-or-later. See NOTICE.
#include "ed2k_upload.h"
#include "ed2k_core.h"
#include "ed2k_io.h"
#include "ed2k_opcodes.h"
#include "ed2k_peer.h"
#include "ed2k_source.h"
#include "mx/log_text.h"
#include "mx/ui_text.h"
#include "mxhash/aich.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QFileInfo>
#include <QtCore/QTimeZone>
#include <QtCore/QtEndian>

#include <algorithm>
#include <QtCore/QRunnable>

namespace mx::ed2k {

static constexpr qint64 kSessionMaxBytes = PARTSIZE + 20 * 1024;     // eMule SESSIONMAXTRANS
static constexpr qint64 kSessionMaxMs = 60LL * 60 * 1000;
static constexpr qint64 kPurgeQueueMs = 60LL * 60 * 1000;
static int s_maxQueue = 1000;   // [kad-616] a variable for tests (setMaxQueueForTests)
static constexpr qint64 kChunk = 10240;
static constexpr int kMovedCheckMs = 4000;   // a session without a sent byte this long after its client asked on a second connection
// [share-ed2k] r2 a slot that got everything it asked for and asks for nothing more this long is given back: the
// client is told (OP_OUTOFPARTREQS, as eMule does when it ends a slot) and queued again, the connection closed
static qint64 s_noRequestMs = 45000;
// ... and it is not offered a slot again before this. Seen with aMule 2.3.3: it may stop reading its socket in the
// middle of a transfer (the bytes stay unread in its receive queue, even after our close) and only gives up the
// blocks it waits for after 100 s without one (DOWNLOADTIMEOUT); a slot offered before that is ignored, one after
// it on a new connection is taken. 45 s + 90 s is past those 100 s.
static qint64 s_noRequestHoldMs = 90000;
static constexpr qint64 kReadErrorHoldMs = 30000;   // [share-ed2k] r2 a part file's read failed: no new slot before
static constexpr int kAskedRangesKept = 6;
static int s_aichPerIp = UploadManager::kAichPerIp;           // [aich-615] r2 (tests change them)
static int s_aichPerMinute = UploadManager::kAichPerMinute;

void UploadManager::setNoRequestTimesForTests(qint64 idleMs, qint64 holdMs)
{
    s_noRequestMs = idleMs;
    s_noRequestHoldMs = holdMs;
}

bool UploadManager::queuedOn(const PeerConnection *pc) const
{
    // a client is in m_clients from its OP_STARTUPLOADREQ (onStartUpload) until dropClient; not uploading = in the queue
    if (!pc || pc->info().userHash.size() != 16) return false;
    const auto it = m_clients.constFind(toHex(pc->info().userHash));
    return it != m_clients.cend() && !it->uploading && it->pc == pc;
}

void UploadManager::setMaxQueueForTests(int n)
{
    s_maxQueue = n;
}

void UploadManager::setAichLimitsForTests(int perIp, int perMinute)
{
    s_aichPerIp = perIp;
    s_aichPerMinute = perMinute;
}

UploadManager::UploadManager(Ed2kCore *core) : QObject(core), m_core(core)
{
    m_pool.setMaxThreadCount(2);
    m_pool.setExpiryTimeout(30000);
    m_aichPool.setMaxThreadCount(kAichJobs);   // [aich-615]
    m_aichPool.setExpiryTimeout(30000);
    m_clock.start();
    m_tick.setInterval(1000);
    connect(&m_tick, &QTimer::timeout, this, &UploadManager::tick);
    m_tick.start();
}

UploadManager::~UploadManager()
{
    m_aichStop.store(true);   // [aich-615] r2 a part being read stops within 1 MiB (a hung share must not hold the quit)
    m_pool.waitForDone();   // workers post results to us: never let them outlive the manager
    m_aichPool.waitForDone();
}

int UploadManager::activeUploads() const
{
    int n = 0;
    for (const Client &c : m_clients) if (c.uploading) ++n;
    return n;
}

int UploadManager::rateBps() const
{
    int r = 0;
    for (const Client &c : m_clients) if (c.uploading) r += c.rateBps;
    return r;
}

void UploadManager::stop()
{
    const QStringList keys = m_clients.keys();
    for (const QString &k : keys) {
        auto it = m_clients.find(k);
        if (it == m_clients.end()) continue;
        if (it->uploading) endSession(*it, QStringLiteral("stopping"), false);
        else dropClient(k);
    }
    m_clients.clear();
    m_waiting.clear();
}

bool UploadManager::lookupFile(const QByteArray &hash, mx::SharedFile *out) const
{
    if (hash.size() != 16) return false;
    return m_core->sharedFile(hash, out);
}

UploadManager::Client *UploadManager::clientFor(PeerConnection *pc, bool create)
{
    const QString key = pc->info().userHash.size() == 16 ? toHex(pc->info().userHash) : pc->peerKey();
    auto it = m_clients.find(key);
    if (it == m_clients.end()) {
        if (!create) return nullptr;
        Client c;
        c.key = key;
        it = m_clients.insert(key, c);
    }
    Client &c = *it;
    // [up-1] an upload session belongs to the connection it runs on: a second connection of the same
    // client (two downloads of one file, a reconnect while the old socket lingers) must not take it
    // over here, or the requests of one were answered on the other and the bytes went uncounted
    // (the row said "0 B sent" while the data flowed). onStartUpload() decides about moving it.
    if (!(c.uploading && c.pc && c.pc != pc && c.pc->isOpen())) c.pc = pc;
    c.userHash = pc->info().userHash;
    c.ip = pc->ip();
    c.port = pc->listenPort();
    c.udpPort = pc->info().udpPort;
    c.udpVersion = pc->info().udpVersion;
    c.cryptUdp = pc->info().supportsCrypt;
    c.cryptOptions = quint8((pc->info().supportsCrypt ? 0x01 : 0) | (pc->info().requestsCrypt ? 0x02 : 0) |
                            (pc->info().requiresCrypt ? 0x04 : 0));
    c.lowId = isLowId(pc->info().clientId) && pc->info().clientId != 0 && !pc->outgoing();
    c.name = pc->info().name;
    c.software = pc->info().software();
    return &c;
}

void UploadManager::sendNoFile(PeerConnection *pc, const QByteArray &hash)
{
    Writer w; w.hash16(hash);
    pc->send(PROT_EDONKEY, OP_FILEREQANSNOFIL, w.data());
    // [share-ed2k] 4 one line for a run of answers about the same file on one connection
    ++m_core->trace().fileNotFound;
    if (pc->property("mxNoFile").toByteArray() == hash) return;
    pc->setProperty("mxNoFile", hash);
    m_core->log(QStringLiteral("file %1: asked for, not shared: answered \"no such file\"").arg(shortHash(hash)));
}

void UploadManager::noteFileRequest(PeerConnection *pc, const QByteArray &hash)
{
    m_core->trace().request(hash);
    if (pc->property("mxAskedFile").toByteArray() == hash) return;   // one line per connection and file
    pc->setProperty("mxAskedFile", hash);
    m_core->log(QStringLiteral("file %1: file request (%2 this session)").arg(shortHash(hash), QString::number(m_core->trace().fileRequests)));
}

void UploadManager::rememberParts(PeerConnection *pc, const QByteArray &hash, const QList<bool> &parts)
{
    QByteArray bits;
    for (bool b : parts) bits.append(b ? '1' : '0');
    pc->setProperty("mxUpPartsFile", hash);
    pc->setProperty("mxUpParts", bits);
}

QList<bool> UploadManager::partsOf(const PeerConnection *pc, const QByteArray &hash)
{
    QList<bool> out;
    if (!pc || pc->property("mxUpPartsFile").toByteArray() != hash) return out;
    for (char c : pc->property("mxUpParts").toByteArray()) out.append(c == '1');
    return out;
}

// [share-ed2k] 1b the extended info of a file request (eMule ProcessExtendedInfo): the requester's part status, kept
// for source exchange; a count of 0 is "nothing yet", a count that does not fit the file is not used
static QList<bool> readExtInfo(Reader &r, const PeerInfo &info, qint64 size, bool *known)
{
    QList<bool> parts;
    *known = false;
    if (info.extendedRequestsVersion > 0 && r.remaining() >= 2) {
        const quint16 n = r.u16();
        const QByteArray bits = r.bytes((n + 7) / 8);
        if (r.ok() && (n == 0 || n == ed2kPartCount(size))) {
            *known = true;
            for (int i = 0; i < dataPartCount(size); ++i) parts.append(n && (quint8(bits[i / 8]) >> (i % 8)) & 1);
        }
    }
    if (info.extendedRequestsVersion > 1 && r.remaining() >= 2) r.u16();
    return parts;
}

void UploadManager::answerFileName(PeerConnection *pc, const QByteArray &hash, Reader &ext, const mx::SharedFile &f)
{
    bool known = false;
    const QList<bool> theirs = readExtInfo(ext, pc->info(), f.size, &known);
    if (known) rememberParts(pc, hash, theirs);
    noteFileRequest(pc, hash);
    Writer w;
    w.hash16(hash).str16(f.name);
    pc->send(PROT_EDONKEY, OP_REQFILENAMEANSWER, w.data());
}

void UploadManager::answerFileStatus(PeerConnection *pc, const mx::SharedFile &f)
{
    Writer w;
    w.hash16(f.hashes.ed2k);
    if (m_core->isPartialFile(f.hashes.ed2k)) w.bytes(m_core->partStatus(f.hashes.ed2k, f.size, false));   // verified parts [share-ed2k] 1d
    else w.u16(0);   // complete file
    pc->send(PROT_EDONKEY, OP_FILESTATUS, w.data());
}

QList<QByteArray> UploadManager::partHashes(const mx::SharedFile &f) const
{
    if (!m_core->ctx().library) return {};
    QList<QByteArray> list = m_core->ctx().library->ed2kPartHashes(f.hashes);
    if (list.isEmpty()) list = m_core->downloadPartHashes(f.hashes.ed2k);   // partial file: the hashset we verified
    if (list.isEmpty()) list = m_computedParts.value(f.hashes.ed2k);       // [share-ed2k] B4
    const int expected = ed2kHashsetCount(f.size);
    if (expected == 0) return {};
    if (list.size() == expected - 1 && f.size % PARTSIZE == 0) list.append(md4(QByteArray()));
    if (list.size() != expected || !verifyHashset(f.hashes.ed2k, f.size, list)) return {};
    return list;
}

void UploadManager::answerHashset(PeerConnection *pc, const QByteArray &hash)
{
    mx::SharedFile f;
    if (!lookupFile(hash, &f)) { ++m_core->trace().hashsetsRefused; sendNoFile(pc, hash); return; }
    const QList<QByteArray> parts = partHashes(f);
    if (parts.isEmpty() && f.size >= PARTSIZE) {
        // [share-ed2k] B4 it was not answered at all, and an eMule asks for the hashset before it asks for a slot: it
        // waited for nothing. A complete file: its part hashes are computed now and sent (and kept). A file still
        // downloading without a trusted hashset, or one that cannot be read: "no such file", as for a file we do
        // not have (eMule throws and closes the connection for a hashset it cannot give)
        const qint64 now = m_clock.elapsed();
        const auto failed = m_hashsetFailedMs.constFind(hash);
        if (m_core->isPartialFile(hash) || (failed != m_hashsetFailedMs.cend() && now - *failed < 10 * 60 * 1000)) {
            ++m_core->trace().hashsetsRefused;
            m_core->log(QStringLiteral("file %1: hashset refused: its part hashes are not known").arg(shortHash(hash)));
            sendNoFile(pc, hash);
            return;
        }
        QList<QPointer<PeerConnection>> &waiting = m_hashsetWaiting[hash];
        waiting.append(pc);
        if (waiting.size() == 1) computeHashset(f);
        return;
    }
    Writer w;
    w.hash16(hash).u16(quint16(parts.size()));
    for (const QByteArray &h : parts) w.hash16(h);
    pc->send(PROT_EDONKEY, OP_HASHSETANSWER, w.data(), true);
    ++m_core->trace().hashsetsAnswered;
    m_core->log(QStringLiteral("file %1: hashset sent (%2 part hashes)").arg(shortHash(hash), QString::number(parts.size())));
}

void UploadManager::computeHashset(const mx::SharedFile &f)
{
    mx::LibraryAccess *lib = m_core->ctx().library;
    const mx::FileHashes hashes = f.hashes;
    const qint64 size = f.size;
    QPointer<UploadManager> self(this);
    m_core->log(QStringLiteral("file %1: hashset asked for, computing its part hashes").arg(shortHash(f.hashes.ed2k)));
    m_pool.start(QRunnable::create([self, this, lib, hashes, size] {
        // worker thread: the file read through the library (thread-safe), MD4 of each part
        QList<QByteArray> parts;
        bool ok = lib != nullptr;
        for (qint64 at = 0; ok && at < size; at += PARTSIZE) {
            QCryptographicHash md(QCryptographicHash::Md4);
            const qint64 end = qMin(size, at + PARTSIZE);
            for (qint64 p = at; ok && p < end;) {
                const qint64 n = qMin<qint64>(end - p, 1 << 20);
                const QByteArray d = lib->read(hashes, p, n);
                ok = d.size() == n;
                md.addData(d);
                p += n;
            }
            parts.append(md.result());
        }
        if (ok && size % PARTSIZE == 0) parts.append(md4(QByteArray()));   // as eMule: an empty last part
        if (!ok || !verifyHashset(hashes.ed2k, size, parts)) parts.clear();
        // the manager waits for its pool in its destructor, so `this` is alive here
        QMetaObject::invokeMethod(this, [self, hashes, parts] {
            if (self) self->onHashsetComputed(hashes.ed2k, parts);
        }, Qt::QueuedConnection);
    }));
}

void UploadManager::onHashsetComputed(const QByteArray &hash, const QList<QByteArray> &parts)
{
    const QList<QPointer<PeerConnection>> waiting = m_hashsetWaiting.take(hash);
    if (parts.isEmpty()) {
        m_hashsetFailedMs.insert(hash, m_clock.elapsed());
        m_core->log(QStringLiteral("file %1: its part hashes could not be computed (not readable, or not the file of that hash)").arg(shortHash(hash)));
    } else {
        if (m_computedParts.size() >= 256) m_computedParts.clear();
        m_computedParts.insert(hash, parts);
        m_hashsetFailedMs.remove(hash);
    }
    for (const QPointer<PeerConnection> &pc : waiting)
        if (pc && pc->isOpen()) answerHashset(pc, hash);
}

void UploadManager::answerMultiPacket(PeerConnection *pc, const Packet &p)
{
    Reader r(p.payload);
    const QByteArray hash = r.hash16();
    qint64 size = 0;
    if (p.opcode == OP_MULTIPACKET_EXT) size = qint64(r.u64());
    if (!r.ok()) return;
    mx::SharedFile f;
    if (!lookupFile(hash, &f) || (size && size != f.size)) { sendNoFile(pc, hash); return; }
    Writer out;
    out.hash16(hash);
    int sources = -1;   // [share-ed2k] 1b asked for sources: 0 = OP_REQUESTSOURCES, else the SX2 version
    noteFileRequest(pc, hash);
    while (r.remaining() > 0) {
        const quint8 sub = r.u8();
        bool stop = false;
        switch (sub) {
        case OP_REQUESTFILENAME: {
            bool known = false;
            const QList<bool> theirs = readExtInfo(r, pc->info(), f.size, &known);
            if (known) rememberParts(pc, hash, theirs);
            out.u8(OP_REQFILENAMEANSWER).str16(f.name);
            break;
        }
        case OP_SETREQFILEID:
            out.u8(OP_FILESTATUS);
            if (m_core->isPartialFile(hash)) out.bytes(m_core->partStatus(hash, f.size, false)); else out.u16(0);   // [share-ed2k] 1d
            break;
        case OP_REQUESTSOURCES2: {
            sources = qMax<int>(1, r.u8());   // version, then options (nothing in them for us)
            r.u16();
            break;
        }
        case OP_REQUESTSOURCES:
            sources = 0;
            break;
        case OP_AICHFILEHASHREQ:
            if (f.hashes.aich.size() == 20 && pc->info().aichVersion > 0) out.u8(OP_AICHFILEHASHANS).bytes(f.hashes.aich);
            break;
        default:
            stop = true;   // unknown sub-opcode: its length is unknown
            break;
        }
        if (stop || !r.ok()) break;
    }
    if (out.size() > 16) pc->send(PROT_EMULE, OP_MULTIPACKETANSWER, out.data());
    if (Client *c = clientFor(pc, false)) c->lastAskMs = m_clock.elapsed();
    if (sources >= 0) answerSources(pc, hash, quint8(sources));   // as eMule: its own packet, after the answer
}

// [share-ed2k] 1b as eMule (ListenSocket.cpp OP_REQUESTSOURCES / OP_REQUESTSOURCES2, PartFile.cpp and KnownFile.cpp
// CreateSrcInfoPacket): the HighID sources we know of the file that have a part the asker does not, at most 501, not
// the asker itself. A file we download: the peers we download it from whose parts we know; a complete file: the clients
// in our upload queue or slots for it. A client gets an answer once in 40 minutes when the file is still downloading
// and has at most 50 sources, else once in 160; only a client that can read it (SX2, or SX1 version 2 or more).
void UploadManager::answerSources(PeerConnection *pc, const QByteArray &hash, quint8 sx2Version)
{
    mx::SharedFile f;
    if (!lookupFile(hash, &f)) return;   // eMule: no answer for a file it does not have
    const PeerInfo &info = pc->info();
    if (sx2Version == 0 && info.sourceExchange1Version <= 1) return;
    constexpr qint64 kReask = 40LL * 60 * 1000, kLatency = 22050, kRareFile = 50, kPenalty = 4;
    const bool partial = m_core->isPartialFile(hash);
    // the candidates: descriptor, part status (empty: unknown), crypt options
    struct Cand { quint32 ip; quint16 port; quint32 serverIp; quint16 serverPort; QByteArray userHash; quint8 crypt; QList<bool> parts; };
    QList<Cand> cands;
    if (partial) {
        for (const QPointer<Ed2kRangeSource> &s : m_core->rangeSources()) {
            if (!s || s->fileHash() != hash || !s->statusKnown()) continue;
            const PeerDescriptor &d = s->peer();
            if (d.isLowId() || !d.ip || !d.port) continue;
            cands.append(Cand{d.ip, d.port, d.serverIp, d.serverPort, d.userHash, d.cryptOptions,
                              Ed2kCore::partsFromRanges(s->available(), f.size)});
        }
    }
    if (cands.isEmpty()) {   // eMule: a part file without sources answers as a complete file
        for (const Client &c : std::as_const(m_clients)) {
            if (c.fileHash != hash || c.lowId || !c.ip || !c.port || !c.pc) continue;
            if (!c.uploading && !m_waiting.contains(c.key)) continue;
            cands.append(Cand{c.ip, c.port, 0, 0, c.userHash, c.cryptOptions, partsOf(c.pc, hash)});
        }
    }
    const QString key = info.userHash.size() == 16 ? toHex(info.userHash) : pc->peerKey();
    const qint64 now = m_clock.elapsed();
    const auto last = m_sxAskedMs.constFind(key);
    if (last != m_sxAskedMs.cend()) {
        const qint64 passed = now - *last + kLatency;
        const bool rare = partial && cands.size() <= kRareFile;
        if (!((passed > kReask && rare) || passed > kReask * kPenalty)) return;
    }
    m_sxAskedMs.insert(key, now);
    if (m_sxAskedMs.size() > 4096) {   // forget who asked longer ago than any limit
        for (auto it = m_sxAskedMs.begin(); it != m_sxAskedMs.end();) {
            if (now - *it > kReask * kPenalty) it = m_sxAskedMs.erase(it); else ++it;
        }
    }
    const QList<bool> theirs = partsOf(pc, hash);
    const quint8 version = sx2Version ? quint8(qMin(int(sx2Version), SOURCEEXCHANGE2_VERSION)) : quint8(qMin(int(info.sourceExchange1Version), SOURCEEXCHANGE2_VERSION));
    Writer w;
    if (sx2Version) w.u8(version);
    w.hash16(hash);
    const qsizetype countAt = w.size();
    w.u16(0);
    int n = 0;
    for (const Cand &c : std::as_const(cands)) {
        if (c.ip == pc->ip() && (c.port == pc->listenPort() || (info.userHash.size() == 16 && c.userHash == info.userHash))) continue;
        if (info.userHash.size() == 16 && c.userHash == info.userHash) continue;
        // [share-ed2k] round 2 never ourselves (a source of our download that is this program)
        PeerDescriptor self;
        self.ip = c.ip;
        self.port = c.port;
        self.userHash = c.userHash;
        if (m_core->isSelfPeer(self)) continue;
        bool needed = true;   // unknown parts on either side: sent
        if (!c.parts.isEmpty()) {
            needed = false;
            for (qsizetype i = 0; i < c.parts.size() && !needed; ++i)
                needed = c.parts[i] && (theirs.isEmpty() || i >= theirs.size() || !theirs[i]);
        }
        if (!needed) continue;
        w.u32(version >= 3 ? qbswap(c.ip) : c.ip).u16(c.port).u32(c.serverIp).u16(c.serverPort);
        if (version >= 2) w.hash16(c.userHash.size() == 16 ? c.userHash : QByteArray(16, '\0'));
        if (version >= 4) w.u8(c.crypt & 0x07);
        if (++n > 500) break;
    }
    if (n == 0) return;   // eMule sends nothing then
    QByteArray payload = w.take();
    payload[countAt] = char(n & 0xff);
    payload[countAt + 1] = char((n >> 8) & 0xff);
    pc->send(PROT_EMULE, sx2Version ? OP_ANSWERSOURCES2 : OP_ANSWERSOURCES, payload, payload.size() > 354);
    ++m_core->trace().sourceAnswers;
    m_core->log(QStringLiteral("file %1: %2 source(s) sent by source exchange (version %3)")
                    .arg(shortHash(hash), QString::number(n), QString::number(version)));
}

void UploadManager::handlePacket(PeerConnection *pc, const Packet &p)
{
    Reader r(p.payload);
    if (p.proto == PROT_EDONKEY) {
        switch (p.opcode) {
        case OP_REQUESTFILENAME: {
            const QByteArray h = r.hash16();
            if (!r.ok()) return;
            mx::SharedFile f;
            if (!lookupFile(h, &f)) { sendNoFile(pc, h); return; }
            answerFileName(pc, h, r, f);
            return;
        }
        case OP_SETREQFILEID: {
            const QByteArray h = r.hash16();
            if (!r.ok()) return;
            mx::SharedFile f;
            if (!lookupFile(h, &f)) { sendNoFile(pc, h); return; }
            noteFileRequest(pc, h);   // [share-ed2k] 4
            answerFileStatus(pc, f);
            return;
        }
        case OP_HASHSETREQUEST: {
            const QByteArray h = r.hash16();
            if (r.ok()) answerHashset(pc, h);
            return;
        }
        case OP_STARTUPLOADREQ: {
            const QByteArray h = r.hash16();
            if (r.ok()) onStartUpload(pc, h);
            return;
        }
        case OP_REQUESTPARTS: onRequestParts(pc, p, false); return;
        case OP_CANCELTRANSFER:
        case OP_END_OF_DOWNLOAD: {
            Client *c = clientFor(pc, false);
            if (!c) return;
            if (c->uploading) endSession(*c, QStringLiteral("cancelled by the client"), false);
            else dropClient(c->key);
            return;
        }
        default: return;
        }
    }
    switch (p.opcode) {
    case OP_REQUESTPARTS_I64: onRequestParts(pc, p, true); return;
    case OP_AICHFILEHASHREQ: {
        const QByteArray h = r.hash16();
        mx::SharedFile f;
        if (r.ok() && lookupFile(h, &f) && f.hashes.aich.size() == 20) {
            Writer w; w.hash16(h).bytes(f.hashes.aich);
            pc->send(PROT_EMULE, OP_AICHFILEHASHANS, w.data());
        }
        return;
    }
    case OP_AICHREQUEST:   // [aich-615]
        answerAichRequest(pc, p);
        return;
    case OP_MULTIPACKET:
    case OP_MULTIPACKET_EXT:
        answerMultiPacket(pc, p);
        return;
    case OP_REQUESTSOURCES2: {   // [share-ed2k] 1b version, options, hash
        const quint8 version = r.u8();
        r.u16();
        const QByteArray h = r.hash16();
        if (r.ok()) answerSources(pc, h, qMax<quint8>(1, version));
        return;
    }
    case OP_REQUESTSOURCES: {
        const QByteArray h = r.hash16();
        if (r.ok()) answerSources(pc, h, 0);
        return;
    }
    default:
        return;   // ext2 (OP_HASHSETREQUEST2, OP_MULTIPACKET_EXT2): not offered
    }
}

// [aich-615] eMule 0.50a DownloadClient.cpp ProcessAICHRequest, SHAHashSet.cpp CreatePartRecoveryData. The request:
// <file hash 16><part u16><AICH root 20>. The answer: <file hash 16><part u16><root 20> and the recovery data
// (AichHasher::partRecoveryData), for a file of at most OLD_MAX_FILE_SIZE <count u16>(<ident u16><hash 20>)*<0 u16>, for
// a larger one <0 u16><count u16>(<ident u32><hash 20>)*; "not available": <file hash 16> alone. The downloader asks
// once and takes one answer (it drops the connection on one it did not ask for), so every request that can be read
// gets exactly one. Answered: a complete shared file (not a running download, not one a download holds) asked with
// the root it was hashed with, a part of more than one block. The part is read again from the disk off the main
// thread and its blocks must lead to that root together with the stored hashes of the other parts; the file's size
// and modification time are checked before and after the read. Limits (ed2k_upload.h), all by the IP address: one
// computation at a time per address, kAichJobs at once, kAichPerIp per address in kAichPerIpWindowMs, kAichPerMinute
// for all; the same part of the same file computed at most once in kAichKeepMs (kAichRefusalKeepMs after a refusal):
// asked again meanwhile, what was found is sent again, and a second client asking for a part being read waits for
// that reading. [aich-615] r2: keyed by address, the reading per address and in all limited (one client made 40 GB a
// minute read before).
void UploadManager::answerAichRequest(PeerConnection *pc, const Packet &p)
{
    Reader r(p.payload);
    const QByteArray hash = r.hash16();
    const quint16 part = r.u16();
    const QByteArray root = r.bytes(20);
    if (!r.ok() || p.payload.size() != 16 + 2 + 20) {   // eMule throws (and drops the connection): no answer
        ++m_core->trace().aichRefused;
        if (!pc->property("mxAichBad").toBool()) {
            pc->setProperty("mxAichBad", true);
            m_core->log(QStringLiteral("AICH request of %1 bytes ignored (not 38)").arg(p.payload.size()));
        }
        return;
    }
    mx::SharedFile f;
    if (!lookupFile(hash, &f)) { refuseAich(pc, hash, part, QStringLiteral("not shared")); return; }
    if (m_core->isPartialFile(hash)) { refuseAich(pc, hash, part, QStringLiteral("still downloading")); return; }
    if (f.hashes.aich.size() != 20) { refuseAich(pc, hash, part, QStringLiteral("its AICH root is not known")); return; }
    if (root != f.hashes.aich) { refuseAich(pc, hash, part, QStringLiteral("asked with another AICH root")); return; }
    const qint64 partCount = (f.size + PARTSIZE - 1) / PARTSIZE;
    if (f.size <= EMBLOCKSIZE || part >= partCount || f.size - qint64(part) * PARTSIZE <= EMBLOCKSIZE) {
        refuseAich(pc, hash, part, QStringLiteral("no such part of more than one block"));
        return;
    }
    mx::LibraryAccess *lib = m_core->ctx().library;
    if (!lib || lib->heldForDownload(f.path)) { refuseAich(pc, hash, part, QStringLiteral("held by a download")); return; }
    QByteArray key = hash;
    key.append(char(part & 0xff)).append(char(part >> 8));
    const qint64 now = m_clock.elapsed();
    if (const auto done = m_aichDone.constFind(key); done != m_aichDone.cend()) {
        if (done->payload.isEmpty() && now - done->atMs < kAichRefusalKeepMs) { refuseAich(pc, hash, part, done->why); return; }
        if (!done->payload.isEmpty() && now - done->atMs < kAichKeepMs) { sendAich(pc, hash, part, done->payload, true); return; }
    }
    const quint32 ip = pc->ip();
    auto waiting = m_aichWaiting.find(key);
    if (waiting != m_aichWaiting.end()) {   // that part is being read: one more waits for it, nothing more is read
        for (const auto &w : std::as_const(*waiting))
            if (w.first == pc) return;   // asked again while it waits: one answer (eMule asks once)
        waiting->append({QPointer<PeerConnection>(pc), ip});
        return;
    }
    if (m_aichIpJob.contains(ip)) { refuseAich(pc, hash, part, QStringLiteral("this address waits for another one")); return; }
    if (m_aichWaiting.size() >= kAichJobs) { refuseAich(pc, hash, part, QStringLiteral("busy with others")); return; }
    // the computations started in the windows (older ones forgotten)
    while (!m_aichStarts.isEmpty() && now - m_aichStarts.first() >= 60 * 1000) m_aichStarts.removeFirst();
    for (auto it = m_aichIpStarts.begin(); it != m_aichIpStarts.end();) {
        while (!it->isEmpty() && now - it->first() >= kAichPerIpWindowMs) it->removeFirst();
        if (it->isEmpty()) it = m_aichIpStarts.erase(it); else ++it;
    }
    if (m_aichIpStarts.value(ip).size() >= s_aichPerIp) {
        refuseAich(pc, hash, part, QStringLiteral("this address asked for %1 parts in 10 minutes").arg(s_aichPerIp));
        return;
    }
    if (m_aichStarts.size() >= s_aichPerMinute) {
        refuseAich(pc, hash, part, QStringLiteral("%1 parts read for others in the last minute").arg(s_aichPerMinute));
        return;
    }
    const QList<QByteArray> parts = lib->aichPartHashes(f.hashes);
    if (parts.size() != partCount) { refuseAich(pc, hash, part, QStringLiteral("its AICH part hashes are not known")); return; }
    m_aichStarts.append(now);
    m_aichIpStarts[ip].append(now);
    m_aichWaiting.insert(key, {{QPointer<PeerConnection>(pc), ip}});
    m_aichIpJob.insert(ip, key);
    computeAich(f, part, parts, key);
}

void UploadManager::refuseAich(PeerConnection *pc, const QByteArray &hash, int part, const QString &why)
{
    Writer w;
    w.hash16(hash);
    pc->send(PROT_EMULE, OP_AICHANSWER, w.data());
    ++m_core->trace().aichRefused;
    // one line for a run of refusals of one file for the same reason on one connection
    const QString mark = shortHash(hash) + why;
    if (pc->property("mxAichRefused").toString() == mark) return;
    pc->setProperty("mxAichRefused", mark);
    m_core->log(QStringLiteral("file %1: AICH recovery data of part %2 refused: %3").arg(shortHash(hash), QString::number(part), why));
}

void UploadManager::sendAich(PeerConnection *pc, const QByteArray &hash, int part, const QByteArray &payload, bool kept)
{
    pc->send(PROT_EMULE, OP_AICHANSWER, payload);
    ++m_core->trace().aichAnswered;
    // one line for a run of the same answer on one connection
    const QString mark = shortHash(hash) + QString::number(part);
    if (pc->property("mxAichSent").toString() == mark) return;
    pc->setProperty("mxAichSent", mark);
    m_core->log(QStringLiteral("file %1: AICH recovery data of part %2 sent (%3 bytes%4)")
                    .arg(shortHash(hash), QString::number(part), QString::number(payload.size()),
                         kept ? QStringLiteral(", computed a moment ago") : QString()));
}

void UploadManager::computeAich(const mx::SharedFile &f, quint16 part, const QList<QByteArray> &partHashes, const QByteArray &key)
{
    mx::LibraryAccess *lib = m_core->ctx().library;
    QPointer<UploadManager> self(this);
    // [aich-615] r2 the modification time as milliseconds since the epoch, taken here: no time zone conversion on the
    // pool thread (two workers converting local times raced inside the C library's tzset)
    const qint64 mtimeMs = f.mtime.isValid() ? f.mtime.toMSecsSinceEpoch() : -1;
    m_aichPool.start(QRunnable::create([self, this, lib, f, part, partHashes, key, mtimeMs] {
        // worker thread: the part read through the library (thread-safe), the SHA-1 of each of its blocks
        auto unchanged = [&f, mtimeMs] {
            if (f.path.isEmpty()) return true;
            const QFileInfo fi(f.path);
            return fi.isFile() && fi.size() == f.size
                   && (mtimeMs < 0 || fi.fileTime(QFileDevice::FileModificationTime, QTimeZone::UTC).toMSecsSinceEpoch() == mtimeMs);
        };
        const qint64 start = qint64(part) * PARTSIZE, end = qMin(f.size, start + PARTSIZE);
        bool ok = lib != nullptr && unchanged();
        mx::hash::AichHasher aich;
        for (qint64 at = start; ok && at < end;) {
            if (m_aichStop.load()) return;   // [aich-615] r2 the manager goes: nothing is sent
            const qint64 n = qMin<qint64>(end - at, 1 << 20);
            const QByteArray d = lib->read(f.hashes, at, n);
            ok = d.size() == n;
            aich.update(d.constData(), d.size());
            at += n;
        }
        if (m_aichStop.load()) return;
        QList<QByteArray> blocks;
        if (ok) {
            aich.finish();
            blocks = aich.blockHashes();
            if (!unchanged()) blocks.clear();
        }
        // the manager waits for its pools in its destructor, so `this` is alive here
        QMetaObject::invokeMethod(this, [self, key, f, part, partHashes, blocks] {
            if (self) self->onAichComputed(key, f, part, partHashes, blocks);
        }, Qt::QueuedConnection);
    }));
}

void UploadManager::onAichComputed(const QByteArray &key, const mx::SharedFile &f, quint16 part, const QList<QByteArray> &partHashes,
                                   const QList<QByteArray> &blocks)
{
    const QList<QPair<QPointer<PeerConnection>, quint32>> waiting = m_aichWaiting.take(key);
    for (const auto &w : waiting)
        if (m_aichIpJob.value(w.second) == key) m_aichIpJob.remove(w.second);
    const QByteArray &hash = f.hashes.ed2k;
    QString why;
    QByteArray payload;
    mx::SharedFile now;
    mx::LibraryAccess *lib = m_core->ctx().library;
    if (blocks.isEmpty()) {
        why = QStringLiteral("the part could not be read, or the file changed");
    } else if (!lookupFile(hash, &now) || now.size != f.size || now.hashes.aich != f.hashes.aich || m_core->isPartialFile(hash)) {
        why = QStringLiteral("not shared as it was any more");
    } else if (!lib || lib->heldForDownload(now.path)) {
        why = QStringLiteral("held by a download");
    } else {
        QByteArray computed;
        const QList<mx::hash::AichHasher::RecoveryHash> data =
            mx::hash::AichHasher::partRecoveryData(f.size, part, partHashes, blocks, &computed);
        const bool large = f.size > OLD_MAX_FILE_SIZE;
        bool fits = !data.isEmpty();
        for (const auto &h : data) fits = fits && (large || h.ident <= 0xFFFF);
        if (!fits || computed != f.hashes.aich) {
            why = QStringLiteral("its blocks do not lead to the AICH root it was hashed with");
        } else {
            Writer w;
            w.hash16(hash).u16(part).bytes(f.hashes.aich);
            if (large) w.u16(0);   // no 16-bit identifiers
            w.u16(quint16(data.size()));
            for (const auto &h : data) {
                if (large) w.u32(h.ident); else w.u16(quint16(h.ident));
                w.bytes(h.hash);
            }
            if (!large) w.u16(0);   // no 32-bit identifiers
            payload = w.take();
        }
    }
    storeAichDone(key, AichDone{payload, why, m_clock.elapsed()});
    for (const auto &w : waiting) {
        if (!w.first || !w.first->isOpen()) continue;
        if (payload.isEmpty()) refuseAich(w.first, hash, part, why);
        else sendAich(w.first, hash, part, payload, false);
    }
}

// [aich-615] r2 at most kAichKept: what is too old to be sent again goes first, then the oldest, one by one
void UploadManager::storeAichDone(const QByteArray &key, const AichDone &done)
{
    m_aichDone.remove(key);
    for (auto it = m_aichDone.begin(); m_aichDone.size() >= kAichKept && it != m_aichDone.end();)
        if (done.atMs - it->atMs >= kAichKeepMs) it = m_aichDone.erase(it); else ++it;
    while (m_aichDone.size() >= kAichKept) {
        auto oldest = m_aichDone.begin();
        for (auto it = m_aichDone.begin(); it != m_aichDone.end(); ++it)
            if (it->atMs < oldest->atMs) oldest = it;
        m_aichDone.erase(oldest);
    }
    m_aichDone.insert(key, done);
}

void UploadManager::handleUdpReask(quint32 ip, quint16 port, const QByteArray &payload, bool obfuscated)
{
    Reader r(payload);
    const QByteArray hash = r.hash16();
    if (!r.ok()) return;
    Client *c = nullptr;
    for (auto it = m_clients.begin(); it != m_clients.end(); ++it)
        if (!it->uploading && it->ip == ip && it->udpPort == port && m_waiting.contains(it->key)) { c = &it.value(); break; }
    const QByteArray uh = (c && (c->cryptUdp || obfuscated)) ? c->userHash : QByteArray();
    mx::SharedFile f;
    if (!lookupFile(hash, &f)) {
        m_core->sendClientUdp(ip, port, OP_FILENOTFOUND, QByteArray(), uh);
        return;
    }
    if (!c) {
        // unknown re-asker: tell it to come back over TCP when we are (almost) full, else stay silent (eMule)
        if (m_waiting.size() + 50 > s_maxQueue) m_core->sendClientUdp(ip, port, OP_QUEUEFULL, QByteArray(), QByteArray());
        return;
    }
    if (c->fileHash != hash) return;
    c->lastAskMs = m_clock.elapsed();
    c->askAgain = false;   // [kad-616] it still wants the file: a slot may be offered again
    Writer w(8);
    if (c->udpVersion > 3) {
        if (m_core->isPartialFile(hash)) w.bytes(m_core->partStatus(hash, f.size, false)); else w.u16(0);   // complete file; [share-ed2k] 1d
    }
    w.u16(quint16(qMin<qsizetype>(m_waiting.indexOf(c->key) + 1, 0xFFFF)));
    m_core->sendClientUdp(ip, port, OP_REASKACK, w.data(), uh);
    ++m_udpReasks;
}

void UploadManager::onStartUpload(PeerConnection *pc, const QByteArray &hash)
{
    mx::SharedFile f;
    if (!lookupFile(hash, &f)) { sendNoFile(pc, hash); return; }
    Client *c = clientFor(pc, true);
    const qint64 now = m_clock.elapsed();
    c->lastAskMs = now;
    c->holdUntilMs = 0;   // [share-ed2k] r2 it asks itself (so it reads what we send): no reason to wait
    c->askAgain = false;  // [kad-616]
    if (c->uploading && c->pc != pc) {
        // [up-1] the session runs on another connection of this client: move it here when that one
        // is gone (a reconnect), else this connection waits its turn like a queued request (one
        // upload slot per client, as in eMule)
        const bool gone = !c->pc || !c->pc->isOpen();
        if (gone && c->fileHash == hash) {
            m_core->log(QStringLiteral("upload to %1 moves to its new connection").arg(userText(pc->describe())));
            c->pc = pc;
            c->pc->uploadRole = true;
            countSentOn(*c);
            pc->send(PROT_EDONKEY, OP_ACCEPTUPLOADREQ);
            return;
        }
        // (remembered: when the session on the other connection ends, this request is taken up; before,
        // it was answered and forgotten, and the client waited for nothing until its next ask)
        c->askedOn = pc;
        c->askedHash = hash;
        Writer w;
        w.u32(1);
        pc->send(PROT_EDONKEY, OP_QUEUERANK, w.data());
        // The client may have left the old connection without our side noticing (its socket lingers,
        // our data piles up in front of it): when nothing more leaves on it for a while, it is closed,
        // the session ends and the request above is served. A client that really uses both connections
        // keeps taking data on the old one and is left alone.
        const QString key = c->key;
        const qint64 sent = c->sessionBytes;
        const QPointer<PeerConnection> old = c->pc;
        QTimer::singleShot(kMovedCheckMs, this, [this, key, sent, old] {
            auto it = m_clients.find(key);
            if (it == m_clients.end() || !it->uploading || !old || it->pc != old) return;
            if (!it->askedOn || !it->askedOn->isOpen() || it->sessionBytes != sent) return;
            m_core->log(QStringLiteral("upload to %1: nothing left on this connection since the client asked on a new one, closing it").arg(userText(old->describe())));
            old->close(MX_TR("the client asked on a new connection"));
        });
        return;
    }
    if (c->uploading) {
        if (c->fileHash == hash) { pc->send(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); return; }
        endSession(*c, QStringLiteral("peer switched file"), true);
        c = clientFor(pc, true);
    }
    const auto blocked = m_blocked.constFind(c->key);
    if (blocked != m_blocked.constEnd()) {
        if (*blocked > now) { if (c->uploadId.isEmpty()) m_clients.remove(c->key); return; }   // cancelled by us: ignore
        m_blocked.remove(c->key);
    }
    const bool fileChanged = c->fileHash != hash && !c->uploadId.isEmpty();
    c->fileHash = hash;
    c->file = f;
    c->partial = m_core->isPartialFile(hash);
    if (!m_waiting.contains(c->key)) {
        if (m_waiting.size() >= s_maxQueue) {
            m_clients.remove(c->key);
            // [kad-616] the buddy link stays, and so does a connection our download from that client runs on
            if (!pc->keptOpen() && !pc->downloadSink()) pc->close(MX_TR("upload queue full"));
            return;
        }
        c->waitingSinceMs = now;
        enqueue(*c);
    } else if (fileChanged) {
        c->reportedRank = -1;   // same queue place, new file name in the row
    }
    process();
    auto it = m_clients.find(pc->info().userHash.size() == 16 ? toHex(pc->info().userHash) : pc->peerKey());
    if (it != m_clients.end() && !it->uploading) {
        const int rank = int(m_waiting.indexOf(it->key)) + 1;
        if (rank > 0) {
            if (pc->info().emuleProtocol) {
                Writer w; w.u16(quint16(qMin(rank, 0xFFFF))).u32(0).u32(0).u16(0);
                pc->send(PROT_EMULE, OP_QUEUERANKING, w.data());
            } else {
                Writer w; w.u32(quint32(rank));
                pc->send(PROT_EDONKEY, OP_QUEUERANK, w.data());
            }
            ++m_core->trace().queueRanks;   // [share-ed2k] 4
            m_core->log(QStringLiteral("file %1: client queued, queue rank %2 of %3").arg(shortHash(hash), QString::number(rank), QString::number(m_waiting.size())));
        }
    }
}

void UploadManager::sharedFilesChanged()
{
    QStringList gone;
    for (auto it = m_clients.cbegin(); it != m_clients.cend(); ++it) {
        if (it->fileHash.size() != 16 || it->partial) continue;   // a running download is served from its verified parts
        if (!lookupFile(it->fileHash, nullptr)) gone << it.key();
    }
    for (const QString &k : std::as_const(gone)) {
        auto it = m_clients.find(k);
        if (it == m_clients.end()) continue;
        Client &c = *it;
        if (c.pc && c.pc->isOpen() && c.pc->handshakeDone()) sendNoFile(c.pc, c.fileHash);
        // [net-611] still shared, only its folder is switched off for eD2k and Kad
        const bool offHere = m_core->ctx().library && m_core->ctx().library->offHere(c.file.hashes);
        if (c.uploading) {
            ++c.counter;   // a block read in flight is dropped
            c.endText = offHere ? MX_TT("Stopped: its folder is switched off for this network")
                                : MX_TT("Stopped: the file is no longer shared");
            endSession(c, offHere ? QStringLiteral("folder switched off for eD2k") : QStringLiteral("file no longer shared"), false);
        } else {
            m_core->log(QStringLiteral("queued client %1 dropped: %2 is no longer shared").arg(userText(c.key), userText(c.file.name)));
            dropClient(k);
        }
    }
    if (!gone.isEmpty()) {
        reportQueue();
        process();
    }
}

void UploadManager::slotsFreed()
{
    process();
}

bool UploadManager::slotFree()
{
    if (!m_core->rateAllowsSlot(activeUploads())) return false;   // [limit-616] a minimum rate per slot
    if (mx::UploadSlots *p = m_core->slotPool()) return p->available(mx::Net::ED2K) > 0;
    return activeUploads() < m_core->uploadSlots();
}

void UploadManager::reportWaiting()
{
    mx::UploadSlots *p = m_core->slotPool();
    if (!p) return;
    // [limit-616] r2 none while the minimum rate per slot allows no new one: a free slot held for us would wait for
    // nothing (the pool's grace, 35 s, again at every free slot)
    const int n = m_core->rateAllowsSlot(activeUploads()) ? startableWaiting() : 0;
    p->setWaiting(mx::Net::ED2K, n, int(m_core->peerConnectTimeoutMs()) + 10000);
}

int UploadManager::startableWaiting() const
{
    // a client that is connected, or that we can call back (HighID), can start now; a LowID client
    // that is not connected only when it asks again (eMule: every half hour)
    int n = 0;
    for (const QString &k : std::as_const(m_waiting)) {
        auto it = m_clients.constFind(k);
        if (it == m_clients.cend()) continue;
        if (it->askAgain && !it->forced) continue;   // [kad-616] r4 not before it asks again: it holds no slot back
        if ((it->pc && it->pc->isOpen() && it->pc->handshakeDone()) || (!it->lowId && it->ip && it->port)) ++n;
    }
    return n;
}

void UploadManager::process()
{
    reportWaiting();
    for (int idx = 0; idx < m_waiting.size();) {
        const QString key = m_waiting[idx];
        auto it = m_clients.find(key);
        if (it == m_clients.end()) { m_waiting.removeAt(idx); continue; }
        Client &c = *it;
        if (!c.forced && !slotFree()) { ++idx; continue; }   // [glue-3] forced: "Start Transfer"
        if (!c.forced && c.holdUntilMs > m_clock.elapsed()) { ++idx; continue; }   // [share-ed2k] r2
        if (!c.forced && c.askAgain) { ++idx; continue; }   // [kad-616]
        if (c.pc && c.pc->isOpen() && c.pc->handshakeDone()) {
            startSession(c);        // removes from m_waiting
            continue;
        }
        // [kad-616] r4 connected with it otherwise: the slot is offered there, a connection of ours would replace that
        // one on its side (Ed2kCore::connectedPeer). A safeguard: peerConnected and peerClosed already keep c.pc on an
        // open connection of the client. Only for the client we are about to call, not for each waiting client per pass
        if (!c.lowId && c.ip && c.port && !c.connectingBack) {
            if (PeerConnection *open = m_core->connectedPeer(c.userHash, c.ip, c.port)) {
                c.pc = open;
                startSession(c);   // removes from m_waiting
                continue;
            }
            // [kad-616] r5 a connection of ours to it is being made (a source of ours dials it): the slot is offered when
            // that one is through its hello (peerConnected); if it fails, the next pass calls the client itself
            if (m_core->connectingPeer(c.userHash, c.ip, c.port)) {
                c.addNextConnect = true;
                ++idx;
                continue;
            }
            PeerDescriptor d;
            d.ip = c.ip;
            d.port = c.port;
            d.userHash = c.userHash;
            d.cryptOptions = c.cryptOptions;   // [enc-1] was 0x01: obfuscated connect-backs to clients without crypt failed
            c.connectingBack = true;
            c.pc = m_core->connectPeerNow(d, Ed2kCore::Asker::Own, "upload slot");   // [iss-11] H1 as eMule (TryToConnect(true))
            if (!c.pc) { c.connectingBack = false; c.addNextConnect = true; }
            ++idx;
            continue;
        }
        c.addNextConnect = true;
        ++idx;
    }
}

void UploadManager::peerConnected(PeerConnection *pc)
{
    if (pc->info().userHash.size() != 16) return;
    auto it = m_clients.find(toHex(pc->info().userHash));
    if (it == m_clients.end() || it->uploading) return;
    it->pc = pc;
    if (it->connectingBack || it->addNextConnect) {
        it->connectingBack = false;
        m_core->log(QStringLiteral("queued client %1 is back").arg(userText(pc->describe())));
        if (it->forced || (slotFree() && it->holdUntilMs <= m_clock.elapsed() && !it->askAgain)) startSession(*it);
    }
}

void UploadManager::peerClosed(PeerConnection *pc)
{
    QStringList keys;
    for (auto it = m_clients.begin(); it != m_clients.end(); ++it)
        if (it->pc == pc) keys << it.key();
    for (const QString &k : keys) {
        auto it = m_clients.find(k);
        if (it == m_clients.end()) continue;
        Client &c = *it;
        if (c.uploading) { endSession(c, QStringLiteral("connection closed"), false); continue; }
        if (c.connectingBack && !pc->handshakeDone()) {
            // could not reach a queued HighID client: forget it (eMule does the same)
            dropClient(k);
            continue;
        }
        c.pc = nullptr;
        c.connectingBack = false;
        // [kad-616] r4 another connection with that client is open (the Kad buddy link, the one our download from it
        // runs on): its slot is offered there, as on the one that went. One look per closed connection of a queued
        // client, not one per waiting client in each pass of process()
        if (PeerConnection *open = m_core->connectedPeer(c.userHash, c.ip, c.port); open && open != pc) c.pc = open;
    }
    QMetaObject::invokeMethod(this, [this] { process(); }, Qt::QueuedConnection);
}

static bool alreadyCompressed(const QString &name)
{
    static const QStringList exts = {
        QStringLiteral("zip"), QStringLiteral("rar"), QStringLiteral("7z"), QStringLiteral("gz"), QStringLiteral("bz2"),
        QStringLiteral("xz"), QStringLiteral("zst"), QStringLiteral("cab"), QStringLiteral("cbz"), QStringLiteral("cbr"),
        QStringLiteral("ace"), QStringLiteral("mp3"), QStringLiteral("ogg"), QStringLiteral("opus"), QStringLiteral("flac"),
        QStringLiteral("aac"), QStringLiteral("m4a"), QStringLiteral("avi"), QStringLiteral("mkv"), QStringLiteral("mp4"),
        QStringLiteral("m4v"), QStringLiteral("webm"), QStringLiteral("ogm"), QStringLiteral("wmv"), QStringLiteral("mov"),
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"), QStringLiteral("gif"), QStringLiteral("webp"),
        QStringLiteral("squashfs"), QStringLiteral("deb"), QStringLiteral("rpm"),
    };
    return exts.contains(QFileInfo(name).suffix().toLower());
}

void UploadManager::startSession(Client &c)
{
    m_waiting.removeAll(c.key);
    if (mx::UploadSlots *p = m_core->slotPool()) p->acquire(mx::Net::ED2K, c.key, true);   // [net-3] checked by the caller
    c.uploading = true;
    c.addNextConnect = false;
    c.connectingBack = false;
    c.blocks.clear();
    c.sentBlocks.clear();
    c.askedRanges.clear();
    c.holdUntilMs = 0;
    c.sessionOver = false;
    c.readPending = false;        // a late result of an earlier session is dropped (counter mismatch)
    c.queuedBytes = 0;
    c.sessionBytes = 0;
    c.sessionStartMs = m_clock.elapsed();
    c.lastRequestMs = m_clock.elapsed();
    c.rateWindowBytes = 0;
    c.rateBps = 0;
    c.counter = ++m_counter;
    c.forced = false;
    c.reportedRank = -1;
    if (c.uploadId.isEmpty())   // [glue-3] a queued client keeps its row id
        c.uploadId = QStringLiteral("ed2k-up-%1-%2").arg(c.key.left(12)).arg(c.counter);
    c.compress = c.pc && c.pc->info().dataCompVersion > 0 && !alreadyCompressed(c.file.name)
                 && m_core->cfg().b(QStringLiteral("ed2k/compressUploads"), true);
    c.pc->uploadRole = true;
    c.pc->setIdleTimeoutMs(120000);
    countSentOn(c);
    c.pc->send(PROT_EDONKEY, OP_ACCEPTUPLOADREQ);
    // [share-ed2k] 4 the file by the start of its hash, the client by nothing (it used to be address and file name)
    m_core->trace().session(c.fileHash);
    m_core->log(QStringLiteral("file %1: upload started (%2 running)").arg(shortHash(c.fileHash), QString::number(activeUploads())));
    report(c);
}

void UploadManager::countSentOn(Client &c)
{
    if (!c.pc) return;
    const QString key = c.key;
    PeerConnection *pc = c.pc;
    disconnect(pc, &PeerConnection::dataSent, this, nullptr);
    connect(pc, &PeerConnection::dataSent, this, [this, key, pc](qint64 n) {
        auto it = m_clients.find(key);
        if (it == m_clients.end() || !it->uploading) return;
        it->sessionBytes += n;   // what was written to the socket for this session
        it->rateWindowBytes += n;
        m_totalUploaded += n;
        m_core->trace().sent(it->fileHash, n);   // [share-ed2k] 4
        if (it->pc == pc) pumpClient(*it);
    });
}

void UploadManager::endSession(Client &c, const QString &why, bool requeue)
{
    const QString key = c.key;
    // a request of this client that waited on its second connection for this session to end
    const QPointer<PeerConnection> asked = c.askedOn;
    const QByteArray askedHash = c.askedHash;
    c.askedOn = nullptr;
    if (asked && asked != c.pc && asked->isOpen())
        QMetaObject::invokeMethod(this, [this, asked, askedHash] {
            if (asked && asked->isOpen() && asked->handshakeDone()) onStartUpload(asked, askedHash);
        }, Qt::QueuedConnection);
    if (c.uploading) {
        c.uploading = false;
        if (m_core->ctx().uploadSlots) m_core->ctx().uploadSlots->release(key);   // [net-3]
        c.blocks.clear();
        if (c.pc) {
            c.pc->conn()->clearDataQueue();
            c.pc->disconnect(this);
            if (requeue && c.pc->isOpen()) c.pc->send(PROT_EDONKEY, OP_OUTOFPARTREQS);
            c.pc->uploadRole = false;
            // [iss-11] H1 back to the timeout of a connection without a transfer (eMule: CONNECTION_TIMEOUT 40 s);
            // the 2 minutes of an upload kept an ended slot's connection in the table that long
            if (!c.pc->downloadSink()) c.pc->setIdleTimeoutMs(45000);
        }
        ++m_core->trace().uploadsEnded;   // [share-ed2k] 4
        m_core->log(QStringLiteral("file %1: upload ended, %2 bytes sent (%3)").arg(shortHash(c.fileHash), QString::number(c.sessionBytes), why));
        report(c, true);
        c.uploadId.clear();   // [glue-3] a re-queued client gets a new (Queued) row
        c.sessionBytes = 0;
    }
    if (requeue) {
        c.waitingSinceMs = m_clock.elapsed();
        if (!m_waiting.contains(key)) enqueue(c);
    } else {
        dropClient(key);
    }
    QMetaObject::invokeMethod(this, [this] { process(); }, Qt::QueuedConnection);
}

void UploadManager::onRequestParts(PeerConnection *pc, const Packet &p, bool i64)
{
    Client *c = clientFor(pc, false);
    if (!c || !c->uploading || c->pc != pc) return;
    Reader r(p.payload);
    const QByteArray hash = r.hash16();
    qint64 st[3], en[3];
    for (qint64 &v : st) v = i64 ? qint64(r.u64()) : qint64(r.u32());
    for (qint64 &v : en) v = i64 ? qint64(r.u64()) : qint64(r.u32());
    if (!r.ok() || hash != c->fileHash || c->sessionOver) return;
    const QList<bool> parts = c->partial ? m_core->availableParts(hash, c->file.size) : QList<bool>();
    for (int i = 0; i < 3; ++i) {
        if (en[i] <= st[i]) continue;
        c->askedRanges.append({st[i], en[i]});   // [share-ed2k] r2 as asked, also a range not taken below
        if (c->askedRanges.size() > kAskedRangesKept) c->askedRanges.removeFirst();
        if (st[i] < 0 || en[i] > c->file.size || en[i] - st[i] > 3 * EMBLOCKSIZE) continue;
        if (c->partial) {
            // partial file: only blocks inside verified parts
            const int pa = int(st[i] / PARTSIZE), pb = int((en[i] - 1) / PARTSIZE);
            if (pa != pb || pa >= parts.size() || !parts[pa]) continue;
        }
        bool dup = false;
        for (const Block &b : c->blocks) if (b.start == st[i] && b.end == en[i]) { dup = true; break; }
        for (const Block &b : c->sentBlocks) if (b.start == st[i] && b.end == en[i]) { dup = true; break; }
        if (dup || c->blocks.size() >= 12) continue;
        c->blocks.append({st[i], en[i]});
    }
    c->lastRequestMs = m_clock.elapsed();
    ++c->requests;   // [limit-616] r2
    pumpClient(*c);
}

void UploadManager::pumpClient(Client &c)
{
    if (!c.uploading || !c.pc || !c.pc->isOpen() || !m_core->ctx().library) return;
    // one block at a time is read + packed on the worker thread; the socket queue stays ≤ 400 KiB
    if (!c.readPending && !c.blocks.isEmpty() && c.pc->conn()->queuedDataBytes() < 400 * 1024) {
        const Block b = c.blocks.takeFirst();
        c.sentBlocks.append(b);
        if (c.sentBlocks.size() > 16) c.sentBlocks.removeFirst();
        c.queuedBytes += b.end - b.start;
        startRead(c, b);
    }
    // session limits (eMule: ~one part or one hour): once reached and others are waiting, accept
    // no further block requests, drain what is queued, then give the slot to the next client
    if (!c.sessionOver && !m_waiting.isEmpty() &&
        (c.queuedBytes >= kSessionMaxBytes || m_clock.elapsed() - c.sessionStartMs > kSessionMaxMs)) {
        c.sessionOver = true;
        c.blocks.clear();
    }
    if (c.sessionOver && !c.readPending && c.pc && c.pc->conn()->queuedDataBytes() == 0)
        endSession(c, QStringLiteral("session limit reached"), true);
}

void UploadManager::startRead(Client &c, const Block &b)
{
    c.readPending = true;
    c.readSinceMs = m_clock.elapsed();   // [limit-616] r2
    ReadJob job;
    job.key = c.key;
    job.counter = c.counter;
    job.block = b;
    mx::LibraryAccess *lib = m_core->ctx().library;
    const mx::FileHashes hashes = c.file.hashes;
    const QByteArray fileHash = c.fileHash;
    const bool compress = c.compress;
    QPointer<UploadManager> self(this);
    m_pool.start(QRunnable::create([self, this, lib, hashes, fileHash, compress, job] {
        // worker thread: LibraryAccess::read is thread-safe; the rest is pure computation
        const Block b = job.block;
#ifdef MX_TEST_HOOKS
        QByteArray data = lib->read(hashes, b.start, b.end - b.start);
        if (data.size() == b.end - b.start) testCorruptOnce("MX_TEST_ED2K_CORRUPT_UP", b.start, data);   // [aich-616]
#else
        const QByteArray data = lib->read(hashes, b.start, b.end - b.start);
#endif
        QList<QPair<QByteArray, qint64>> packets;
        const bool ok = data.size() == b.end - b.start;
        bool packed = false;
        if (ok) {
            const bool large = b.end > 0xFFFFFFFFLL;
            QByteArray z;
            if (compress) z = zlibCompress(data, 1);
            if (!z.isEmpty() && z.size() < data.size()) {
                packed = true;
                const int nChunks = int((z.size() + kChunk - 1) / kChunk);
                qint64 accounted = 0;
                for (int i = 0; i < nChunks; ++i) {
                    const QByteArray part = z.mid(qsizetype(i) * kChunk, kChunk);
                    Writer w(part.size() + 32);
                    w.hash16(fileHash);
                    if (large) w.u64(quint64(b.start)); else w.u32(quint32(b.start));
                    w.u32(quint32(z.size()));
                    w.bytes(part);
                    const qint64 share = (i + 1 == nChunks) ? (data.size() - accounted) : (qint64(part.size()) * data.size() / z.size());
                    accounted += share;
                    packets.append({encodePacket(PROT_EMULE, large ? OP_COMPRESSEDPART_I64 : OP_COMPRESSEDPART, w.data()), share});
                }
            } else {
                for (qint64 off = 0; off < data.size(); off += kChunk) {
                    const qint64 n = qMin<qint64>(kChunk, data.size() - off);
                    const qint64 s = b.start + off, e = s + n;
                    const bool wide = e > 0xFFFFFFFFLL;   // [share-ed2k] r2 per packet, as eMule (UploadDiskIOThread.cpp)
                    Writer w(n + 40);
                    w.hash16(fileHash);
                    if (wide) w.u64(quint64(s)).u64(quint64(e)); else w.u32(quint32(s)).u32(quint32(e));
                    w.bytes(data.constData() + off, n);
                    packets.append({wide ? encodePacket(PROT_EMULE, OP_SENDINGPART_I64, w.data()) : encodePacket(PROT_EDONKEY, OP_SENDINGPART, w.data()), n});
                }
            }
        }
        // the manager waits for its pool in its destructor, so `this` is alive here
        QMetaObject::invokeMethod(this, [self, job, packets, ok, packed] {
            if (self) self->onReadDone(job, packets, ok, packed);
        }, Qt::QueuedConnection);
    }));
}

void UploadManager::onReadDone(const ReadJob &job, const QList<QPair<QByteArray, qint64>> &packets, bool ok, bool packed)
{
    auto it = m_clients.find(job.key);
    if (it == m_clients.end() || it->counter != job.counter) return;   // session ended meanwhile
    Client &c = *it;
    c.readPending = false;
    c.readMs += m_clock.elapsed() - c.readSinceMs;   // [limit-616] r2
    if (!c.uploading || !c.pc || !c.pc->isOpen()) return;
    if (!ok) {
        // [share-ed2k] r2 a file still downloading: its parts were checked when the block was asked for, the read
        // checks again (the engine's verified set may have shrunk meanwhile: a part found damaged, the part file
        // closed or moved). The client is told the eMule way (OP_OUTOFPARTREQS) and stays queued, so it asks again
        // with the part status of then instead of waiting for the block; not offered a slot again for a while.
        // A complete file that cannot be read: dropped, as before.
        const QString why = QStringLiteral("read error at %1-%2").arg(QString::number(job.block.start), QString::number(job.block.end));
        if (c.partial) {
            c.holdUntilMs = m_clock.elapsed() + kReadErrorHoldMs;
            endSession(c, why, true);
        } else {
            endSession(c, why, false);
        }
        return;
    }
    if (packed) ++m_packedBlocks; else ++m_plainBlocks;
    for (const auto &pk : packets) c.pc->queueData(pk.first, pk.second);
    pumpClient(c);
}

mx::TransferInfo UploadManager::info(const Client &c) const
{
    mx::TransferInfo t;
    t.id = c.uploadId;
    t.isUpload = true;
    t.name = c.file.name;
    t.savePath = c.file.path;
    t.size = c.file.size;
    t.done = c.sessionBytes;
    t.rateUpBps = c.rateBps;
    const int rank = c.uploading ? -1 : int(m_waiting.indexOf(c.key)) + 1;
    t.state = c.uploading ? mx::TransferState::Transferring
                          : rank > 0 ? mx::TransferState::Queued
                          : !c.endText.isEmpty() ? mx::TransferState::Error : mx::TransferState::Completed;
    t.statusText = c.uploading ? MX_TT("Uploading")
                   : rank > 0  ? MX_TT("Queued (position %1 of %2)").num(rank).num(m_waiting.size())
                   : !c.endText.isEmpty() ? c.endText : MX_TT("Finished");
    t.priority = c.priority;
    t.queuePosition = rank > 0 ? rank : 0;
    t.hashes = c.file.hashes;
    t.networks = {mx::Net::ED2K};
    t.peer.net = mx::Net::ED2K;
    t.peer.id = c.userHash.size() == 16 ? toHex(c.userHash) : c.key;
    t.peer.name = c.name.isEmpty() ? t.peer.id : c.name;
    t.peer.address = QStringLiteral("%1:%2").arg(ipToString(c.ip)).arg(c.port);
    mx::TransferSource s;
    s.net = mx::Net::ED2K;
    s.user = t.peer;
    s.statusText = t.statusText;
    s.bytes = c.sessionBytes;
    s.rateBps = c.rateBps;
    s.connection = QStringLiteral("eD2k");
    s.client = c.software;
    t.sources = {s};
    t.sourcesTotal = 1;
    t.sourcesActive = c.uploading ? 1 : 0;
    t.added = QDateTime::currentDateTime().addMSecs(-(m_clock.elapsed() - (c.uploading ? c.sessionStartMs : c.waitingSinceMs)));
    return t;
}

void UploadManager::report(Client &c, bool finished)
{
    if (c.uploadId.isEmpty()) return;
    emit m_core->uploadChanged(info(c));
    if (finished) emit m_core->uploadFinished(c.uploadId);
}

void UploadManager::tick()
{
    const qint64 now = m_clock.elapsed();
    QStringList keys = m_clients.keys();
    for (const QString &k : keys) {
        auto it = m_clients.find(k);
        if (it == m_clients.end()) continue;
        Client &c = *it;
        if (c.uploading) {
            c.rateBps = int(c.rateWindowBytes);   // bytes during the last second
            c.rateWindowBytes = 0;
            if (!c.pc || !c.pc->isOpen()) { endSession(c, QStringLiteral("connection lost"), false); continue; }
            // [share-ed2k] r2 nothing asked, nothing to send, nothing being read (a read in progress is a request
            // not yet answered): the slot is given back the eMule way, the client queued again
            if (c.blocks.isEmpty() && !c.readPending && c.pc->conn()->queuedDataBytes() == 0 &&
                now - c.lastRequestMs > s_noRequestMs) {
                auto ranges = [](const QList<Block> &l) {
                    QStringList out;
                    for (const Block &b : l) out << QStringLiteral("%1-%2").arg(QString::number(b.start), QString::number(b.end));
                    return out.isEmpty() ? QStringLiteral("none") : out.join(QLatin1Char(' '));
                };
                m_core->log(QStringLiteral("file %1: no requests for %2 s; last asked %3; last sent %4")
                                .arg(shortHash(c.fileHash), QString::number((now - c.lastRequestMs) / 1000),
                                     ranges(c.askedRanges), ranges(c.sentBlocks.mid(qMax<qsizetype>(0, c.sentBlocks.size() - kAskedRangesKept)))));
                const QPointer<PeerConnection> pc = c.pc;
                c.holdUntilMs = now + s_noRequestHoldMs;
                endSession(c, QStringLiteral("no requests"), true);   // OP_OUTOFPARTREQS, back in the queue
                // a new connection, later: the client may no longer read this one. [kad-616] Not the Kad buddy link:
                // it was open before the upload and stays (its pings tell whether the other side still reads it). A
                // slot is offered there again only when the client asks again: before, the closed link left a LowID
                // client (the node we are the buddy of is one) without a slot until it asked, and the open link must
                // not turn that into an offer after every hold. [kad-616] r4 The same for a connection our download
                // from that client runs on (a source takes the open connection, Ed2kCore::connectedPeer): closing it
                // ended our download
                if (pc && (pc->keptOpen() || pc->downloadSink())) c.askAgain = true;
                else if (pc) pc->close(MX_TR("idle timeout"));
                continue;
            }
            pumpClient(c);
            auto again = m_clients.find(k);
            if (again != m_clients.end() && again->uploading) report(*again);
        } else if (now - c.lastAskMs > kPurgeQueueMs) {
            dropClient(k);
        }
    }
    for (auto it = m_blocked.begin(); it != m_blocked.end();)
        it = it.value() <= now ? m_blocked.erase(it) : std::next(it);
    process();
    reportQueue();
    if (++m_logTicks >= 10) {
        m_logTicks = 0;
        logUploads();
    }
}

// [limit-616] Every 10 s while the upload limit is shared by two networks or more, or by two eD2k uploads or more, or
// [r2b] while the one eD2k upload moved under 1 KiB/s and another network uploads: per upload what it sent, its part of
// the limit, what its socket had not sent yet, and what its data mostly waited for (the limit, the socket, a request of
// the client, a read of ours). Numbers only: the uploads are counted, not named
void UploadManager::logUploads()
{
    mx::RateLimiter *lim = m_core->ctx().limiter;
    const int limit = lim ? lim->limitBps(mx::RateLimiter::Up) : 0;
    const int running = activeUploads();
    const qint64 nowMs = m_clock.elapsed();
    QStringList each;
    qint64 least = -1;   // bytes of the upload that sent the least
    for (auto it = m_clients.begin(); it != m_clients.end(); ++it) {
        Client &c = *it;
        if (!c.uploading || !c.pc || !c.pc->conn()) continue;
        Ed2kConnection *conn = c.pc->conn();
        const Ed2kConnection::UpWaits w = conn->upWaits();
        const qint64 readMs = c.readMs + (c.readPending ? nowMs - c.readSinceMs : 0);
        auto since = [](qint64 now, qint64 last) { return now >= last ? now - last : now; };   // a new session or connection
        const qint64 sent = since(c.sessionBytes, c.logBytes), l = since(w.limitMs, c.logLimitMs), s = since(w.socketMs, c.logSocketMs),
                     d = since(w.dataMs, c.logDataMs), all = qMax<qint64>(1, l + s + d), read = qMin(d, since(readMs, c.logReadMs));
        const int requests = c.requests - c.logRequests;
        c.logBytes = c.sessionBytes;
        c.logLimitMs = w.limitMs;
        c.logSocketMs = w.socketMs;
        c.logDataMs = w.dataMs;
        c.logReadMs = readMs;
        c.logRequests = c.requests;
        if (limit <= 0) continue;
        least = least < 0 ? sent : qMin(least, sent);
        each << QStringLiteral("#%1 %2 KiB, part %3 KiB/s, unsent %4 KiB, waited for the limit %5 %, the socket %6 %, a request %7 % (%8 "
                               "requests), our read %9 %")
                    .arg(QString::number(each.size() + 1), QString::number(sent / 1024),
                         QString::number(lim->flowShareBps(mx::RateLimiter::Up, mx::Net::ED2K, conn) / 1024),
                         QString::number(conn->socketBacklog() / 1024), QString::number(l * 100 / all), QString::number(s * 100 / all),
                         QString::number((d - read) * 100 / all), QString::number(requests), QString::number(read * 100 / all));
    }
    if (limit <= 0) return;
    const int others = lim->uploadNetworks();   // networks that moved 1 KiB/s or more (eD2k among them if it did)
    const bool stuck = running == 1 && least >= 0 && least < 10 * 1024 && others >= 1;
    if (!each.isEmpty() && (others >= 2 || running >= 2 || stuck))
        m_core->log(QStringLiteral("uploads under the shared limit of %1 KiB/s in 10 s: %2")
                        .arg(QString::number(limit / 1024), each.join(QStringLiteral("; "))));
    // [limit-616] r2b why eD2k runs the uploads it runs: its queue, the shared slots by network, and the minimum per
    // slot with what it counts. While something uploads or waits under a limit
    if (running == 0 && m_waiting.isEmpty()) return;
    QString pool;
    if (mx::UploadSlots *p = m_core->slotPool()) {
        QStringList by;
        for (int n = 0; n <= int(mx::LastNet); ++n)
            if (const int u = p->usedBy(mx::Net(n)); u > 0) by << QStringLiteral("%1 %2").arg(mx::netName(mx::Net(n)), QString::number(u));
        pool = QStringLiteral("shared slots %1 of %2 used (%3)")
                   .arg(QString::number(p->used()), QString::number(p->total()), by.isEmpty() ? QStringLiteral("none") : by.join(QStringLiteral(", ")));
    } else {
        pool = QStringLiteral("own slots %1 of %2 used").arg(QString::number(running), QString::number(m_core->uploadSlots()));
    }
    const int queued = int(m_waiting.size()), startable = startableWaiting(),
              wanting = lim->wantingFlows(mx::RateLimiter::Up, mx::Net::ED2K);
    const bool allowed = m_core->rateAllowsSlot(running);
    // the same figures again only every 10 minutes: a queue that does not move would write this line 8,600 times a day
    const QList<qint64> figures{limit, queued, startable, running, wanting, allowed ? 1 : 0};
    if (figures == m_slotsFigures && pool == m_slotsPool && nowMs - m_slotsLineMs < 600000) return;
    m_slotsFigures = figures;
    m_slotsPool = pool;
    m_slotsLineMs = nowMs;
    m_core->log(QStringLiteral("slots under the limit of %1 KiB/s: %2 queued, %3 could start now; %4; minimum per slot %5 KiB/s, %6 running, "
                               "%7 uploads of other networks wanting more, a new slot %8")
                    .arg(QString::number(limit / 1024), QString::number(queued), QString::number(startable), pool,
                         QString::number(Ed2kCore::minSlotBps(limit) / 1024), QString::number(running), QString::number(wanting),
                         allowed ? QStringLiteral("allowed") : QStringLiteral("not allowed")));
}

// ---------------------------------------------------------------- [glue-3] queue control
void UploadManager::enqueue(Client &c)
{
    if (!m_waiting.contains(c.key)) m_waiting.append(c.key);
    if (c.uploadId.isEmpty())
        c.uploadId = QStringLiteral("ed2k-up-%1-%2").arg(c.key.left(12)).arg(++m_counter);
    c.reportedRank = -1;
    sortWaiting();
    reportQueue();
    reportWaiting();
}

void UploadManager::sortWaiting()
{
    // priority first (high → front), FIFO inside a priority (m_waiting is already in arrival order)
    std::stable_sort(m_waiting.begin(), m_waiting.end(), [this](const QString &a, const QString &b) {
        return m_clients.value(a).priority > m_clients.value(b).priority;
    });
}

void UploadManager::reportQueue()
{
    for (int i = 0; i < m_waiting.size(); ++i) {
        auto it = m_clients.find(m_waiting[i]);
        if (it == m_clients.end() || it->uploading || it->uploadId.isEmpty()) continue;
        if (it->reportedRank == i + 1) continue;
        it->reportedRank = i + 1;
        emit m_core->uploadChanged(info(*it));
    }
}

void UploadManager::dropClient(const QString &key)
{
    m_waiting.removeAll(key);
    reportWaiting();
    auto it = m_clients.find(key);
    if (it == m_clients.end()) return;
    if (it->uploading && m_core->ctx().uploadSlots) m_core->ctx().uploadSlots->release(key);   // [net-3]
    const QString id = it->uploading ? QString() : it->uploadId;
    m_clients.erase(it);
    if (!id.isEmpty()) emit m_core->uploadFinished(id);   // the core removes a row that was only queued
    for (auto &c : m_clients) c.reportedRank = -1;        // positions behind it moved
}

UploadManager::Client *UploadManager::clientByUploadId(const QString &uploadId)
{
    if (uploadId.isEmpty()) return nullptr;
    for (auto it = m_clients.begin(); it != m_clients.end(); ++it)
        if (it->uploadId == uploadId) return &it.value();
    return nullptr;
}

QStringList UploadManager::waitingUploadIds() const
{
    QStringList out;
    for (const QString &k : m_waiting) out << m_clients.value(k).uploadId;
    return out;
}

bool UploadManager::startUploadNow(const QString &uploadId)
{
    Client *c = clientByUploadId(uploadId);
    if (!c) return false;
    if (c->uploading) return true;
    if (!m_waiting.contains(c->key)) return false;
    c->forced = true;
    c->priority = qMax(c->priority, 1);
    sortWaiting();
    m_core->log(QStringLiteral("upload slot forced for %1").arg(c->name.isEmpty() ? userText(c->key) : userText(c->name))
);
    process();   // starts it now when connected, else connects back (LowID: when it re-asks)
    reportQueue();
    return true;
}

bool UploadManager::setUploadPriority(const QString &uploadId, int priority)
{
    Client *c = clientByUploadId(uploadId);
    if (!c) return false;
    c->priority = qBound(-1, priority, 1);
    if (!c->uploading) {
        sortWaiting();
        for (auto &o : m_clients) o.reportedRank = -1;
        reportQueue();
    } else {
        report(*c);
    }
    return true;
}

bool UploadManager::cancelUpload(const QString &uploadId)
{
    Client *c = clientByUploadId(uploadId);
    if (!c) return false;
    const QString key = c->key;
    m_blocked.insert(key, m_clock.elapsed() + 10 * 60 * 1000);   // do not take it back right away
    if (c->uploading) {
        c->priority = 0;
        endSession(*c, QStringLiteral("cancelled locally"), false);
    } else {
        dropClient(key);
    }
    return true;
}

} // namespace mx::ed2k

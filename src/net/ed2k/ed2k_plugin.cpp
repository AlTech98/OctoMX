// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed2k_plugin.h"
#include "mx/net_policy.h"
#include "ed2k_plugin_impl.h"
#include "mx/ui_text.h"

#include <QtCore/QTimer>
#include "ed2k_io.h"
#include "ed2k_opcodes.h"
#include "ed2k_server.h"
#include "ed2k_source.h"
#include "ed2k_upload.h"
#include "kad/kad_plugin.h"

namespace mx::ed2k {

std::shared_ptr<Ed2kCore> makeSharedCore()
{
    return std::shared_ptr<Ed2kCore>(new Ed2kCore(nullptr));
}

Ed2kPlugin::Ed2kPlugin(QObject *parent) : Ed2kPlugin(makeSharedCore(), parent) {}

Ed2kPlugin::Ed2kPlugin(std::shared_ptr<Ed2kCore> core, QObject *parent) : mx::NetworkPlugin(parent), m_core(std::move(core))
{
    wire();
}

bool Ed2kPlugin::primary() const
{
    return m_core->facadeActive(Ed2kCore::FacadeEd2k) || !m_core->facadeActive(Ed2kCore::FacadeKad);
}

void Ed2kPlugin::wire()
{
    Ed2kCore *c = m_core.get();
    connect(c, &Ed2kCore::statusChanged, this, [this] { emit statusChanged(status()); });
    connect(c, &Ed2kCore::serversChanged, this, &NetworkPlugin::serversChanged);
    connect(c, &Ed2kCore::searchHits, this, &NetworkPlugin::searchHits);
    connect(c, &Ed2kCore::searchDone, this, &NetworkPlugin::searchDone);
    connect(c, &Ed2kCore::searchCut, this, &NetworkPlugin::searchCut);   // [iss-2]
    connect(c, &Ed2kCore::sourcesFound, this, [this](const QString &id, const QList<mx::SearchSource> &list) {
        QList<mx::SearchSource> mine;
        for (const mx::SearchSource &s : list) if (s.net != mx::Net::Kad) mine << s;   // Kad sources go via the Kad plugin
        if (!mine.isEmpty()) emit sourcesFound(id, mine);
    });
    connect(c, &Ed2kCore::hashesLearned, this, [this](const QString &id, const mx::FileHashes &h) { if (primary()) emit hashesLearned(id, h); });
    connect(c, &Ed2kCore::hashSetLearned, this, [this](const QString &id, const QString &k, qint64 u, const QList<QByteArray> &hs) {
        if (primary()) emit hashSetLearned(id, k, u, hs);
    });
    connect(c, &Ed2kCore::uploadChanged, this, [this](const mx::TransferInfo &t) { if (primary()) emit uploadChanged(t); });
    connect(c, &Ed2kCore::uploadFinished, this, [this](const QString &id) { if (primary()) emit uploadFinished(id); });
    connect(c, &Ed2kCore::logMessage, this, [this](const QString &t) { if (primary()) emit logMessage(t); });
    connect(c, &Ed2kCore::serverMessage, this, &NetworkPlugin::serverMessage);   // [glue-2]
}

Ed2kPlugin::~Ed2kPlugin()
{
    if (m_started) m_core->release(Ed2kCore::FacadeEd2k);
}

void Ed2kPlugin::init(const mx::PluginContext &ctx)
{
    m_core->init(ctx);
    m_inited = true;
}

void Ed2kPlugin::start()
{
    if (!m_inited || m_started) return;
    m_started = true;
    m_core->acquire(Ed2kCore::FacadeEd2k);
}

void Ed2kPlugin::stop()
{
    if (!m_started) return;
    m_started = false;
    m_core->release(Ed2kCore::FacadeEd2k);
}

mx::NetworkStatus Ed2kPlugin::status() const
{
    mx::NetworkStatus st;
    st.net = mx::Net::ED2K;
    st.listenPort = m_core->tcpPort();
    if (!m_started) {
        st.state = mx::ConnState::Disconnected;
        // [iss-11] loopback only; [lang-1] whole texts
        st.statusText = mx::netpolicy::loopbackOnly() ? MX_TT("Offline, restricted to this computer (MX_LOOPBACK_ONLY)") : MX_TT("Offline");
        return st;
    }
    ServerManager *sm = m_core->servers();
    ServerConnection *c = sm ? sm->current() : nullptr;
    mx::TypedText text = sm ? sm->statusText() : mx::TypedText();   // [lang-1] review 3: typed
    if (c) {
        st.state = mx::ConnState::Connected;
        st.peers = 1;
        if (c->info().users) st.usersOnline = c->info().users;
        if (c->info().files) st.filesOnline = c->info().files;
        st.firewalled = c->lowId() || !m_core->listening();
        if (c->reportedIp()) st.externalAddress = ipToString(c->reportedIp());
        const int up = m_core->uploads()->activeUploads();
        if (up) text = MX_TT("%1, %2").arg(text).arg(mx::typedNoun(up, MX_TR("upload")));
    } else {
        st.state = mx::ConnState::Connecting;
        st.firewalled = !m_core->listening();
    }
    // [iss-11] G-2
    if (mx::netpolicy::loopbackOnly()) text = MX_TT("%1, restricted to this computer (MX_LOOPBACK_ONLY)").arg(text);
    st.statusText = text;
    st.rateDownBps = m_core->rateDownBps();
    st.rateUpBps = m_core->rateUpBps();
    return st;
}

bool Ed2kPlugin::fileOffered(const mx::SharedFile &f) const
{
    return m_started && m_core->servers() && m_core->servers()->offered(f.hashes.ed2k);
}

// [share-ed2k] round 2 (pubview, mx/publish_info.h) what the offer to the server proves, from memory: Sent to the
// server we are logged in to since the time it went out on this login (a server confirms nothing: never Confirmed);
// Waiting for its turn in the paced offer, with when its packet is due; NotPossible over the eD2k limit, over 4 GB
// to a server without large files, or beyond the server's file limit; NotKnown when the file is not in our lists
// (not given to the plugin yet). The evidence is this run's upload trace of the file (counted for every file: 0 is
// "none this run", nothing is kept over a restart). Files still downloading are offered too but are not in Shared
// Files, so they are not asked for here.
mx::PublishInfo Ed2kPlugin::publishInfo(const mx::SharedFile &f) const
{
    using mx::PublishInfo;
    using mx::PublishReason;
    using mx::PublishState;
    ServerManager *sm = m_started ? m_core->servers() : nullptr;
    ServerConnection *c = sm ? sm->current() : nullptr;
    if (!c) return PublishInfo::make(mx::Net::ED2K, PublishState::Off, PublishReason::NotConnected);
    const QString server = c->info().name.isEmpty() ? c->id() : c->info().name;
    const ServerManager::OfferState o = sm->offerState(f.hashes.ed2k);
    PublishInfo i = PublishInfo::make(mx::Net::ED2K, PublishState::NotKnown);
    if (o.kind == ServerManager::OfferState::Offered) {
        i.state = PublishState::Sent;
        i.where = server;
        if (o.offeredAtMs > 0) i.since = QDateTime::fromMSecsSinceEpoch(o.offeredAtMs);
    } else if (f.size > MAX_FILE_SIZE) {
        i = PublishInfo::make(mx::Net::ED2K, PublishState::NotPossible, PublishReason::Ed2kTooLarge);
        i.args << qint64(MAX_FILE_SIZE);
    } else if (f.size > OLD_MAX_FILE_SIZE && !(c->tcpFlags() & SRV_TCPFLG_LARGEFILES)) {
        i = PublishInfo::make(mx::Net::ED2K, PublishState::NotPossible, PublishReason::Ed2kNoLargeFiles);
        i.args << server;
        i.where = server;
    } else if (o.kind == ServerManager::OfferState::OverCap) {
        i = PublishInfo::make(mx::Net::ED2K, PublishState::NotPossible, PublishReason::Ed2kOverServerLimit);
        i.args << o.cap;
        i.where = server;
    } else if (o.kind == ServerManager::OfferState::Queued) {
        i = PublishInfo::make(mx::Net::ED2K, PublishState::Waiting, PublishReason::Ed2kOfferQueue);
        i.where = server;
        if (o.dueMs > 0) i.due = QDateTime::fromMSecsSinceEpoch(o.dueMs);
    }
    const UploadCounts u = m_core->trace().perFile.value(f.hashes.ed2k);
    i.evidence.requests = qint64(u.requests);
    i.evidence.uploadsStarted = qint64(u.sessions);
    i.evidence.bytesUploaded = qint64(u.bytes);
    if (u.lastRequestMs > 0) i.evidence.lastRequest = QDateTime::fromMSecsSinceEpoch(u.lastRequestMs);
    if (const qint64 last = qMax(u.lastSessionMs, u.lastBytesMs); last > 0) i.evidence.lastUpload = QDateTime::fromMSecsSinceEpoch(last);
    return i;
}

QList<mx::ServerEntry> Ed2kPlugin::servers() const { return m_core->servers() ? m_core->servers()->entries() : QList<mx::ServerEntry>{}; }
void Ed2kPlugin::addServer(const QString &address, const QString &name) { if (m_core->servers()) m_core->servers()->addServer(address, name, true); }
void Ed2kPlugin::removeServer(const QString &id) { if (m_core->servers()) m_core->servers()->removeServer(id); }
void Ed2kPlugin::connectServer(const QString &id) { if (m_core->servers()) m_core->servers()->chooseServer(id); }   // [share-ed2k] issue 55
void Ed2kPlugin::disconnectServer(const QString &id) { if (m_core->servers()) m_core->servers()->disconnectServer(id); }

// [glue-2] server.met import (plain or gzip'ed); text lists are left to the core (-1)
int Ed2kPlugin::importServers(const QByteArray &data)
{
    if (!m_core->servers()) return -1;
    QList<ServerInfo> list;
    if (!parseServerMetDownload(data, &list) || list.isEmpty()) return -1;
    m_core->servers()->mergeServers(list, true);
    m_core->servers()->save();
    emit serversChanged();
    return int(list.size());
}

void Ed2kPlugin::search(const mx::SearchQuery &q)
{
    if (!m_started || !m_core->servers()) {
        QMetaObject::invokeMethod(this, [this, id = q.id] { emit searchDone(id); }, Qt::QueuedConnection);
        return;
    }
    m_core->servers()->search(q);
}

void Ed2kPlugin::cancelSearch(quint32 queryId) { if (m_core->servers()) m_core->servers()->cancelSearch(queryId); }
void Ed2kPlugin::searchFull(quint32 queryId) { if (m_core->servers()) m_core->servers()->searchFull(queryId); }   // [search-1]

void Ed2kPlugin::findSources(const QString &downloadId, const mx::FileHashes &h, qint64 size, const QString &name)
{
    m_core->findSources(downloadId, h, size, name);
}

void Ed2kPlugin::stopFindSources(const QString &downloadId) { m_core->stopFindSources(downloadId); }

mx::RangeSource *Ed2kPlugin::openSource(const QString &downloadId, const mx::FileHashes &h, qint64 size,
                                        const mx::SearchSource &src)
{
    if (src.net != mx::Net::ED2K && src.net != mx::Net::Kad && src.net != mx::Net::Unknown) return nullptr;
    return openEd2kSource(m_core.get(), downloadId, h, size, src);
}

mx::RangeSource *openEd2kSource(Ed2kCore *core, const QString &downloadId, const mx::FileHashes &h, qint64 size,
                                const mx::SearchSource &src)
{
    if (h.ed2k.size() != 16 || size <= 0 || size > MAX_FILE_SIZE) return nullptr;
    PeerDescriptor d;
    if (!parsePeerUri(src.uri, &d)) {
        // ed2k:// link (search hit or a link's "sources," entry): ip:port[:cryptoptions[:userhash]]
        if (!parseLinkSource(src.user.address, &d)) return nullptr;
        if (d.userHash.size() != 16) {
            const QByteArray uh = fromHex(src.user.id, 16);
            if (uh.size() == 16) d.userHash = uh;
        }
    }
    if (d.fileHash.size() == 16 && d.fileHash != h.ed2k) return nullptr;
    if (!d.isLowId() && !d.needsKadCallback() && !core->acceptableSourceIp(d.ip)) return nullptr;
    if (core->isSelfPeer(d)) return nullptr;   // [share-ed2k] round 2 a search hit or link source that is this program
    core->ensureDownload(downloadId, h, size, QString());
    return new Ed2kRangeSource(core, downloadId, h, size, src, d);
}

void Ed2kPlugin::setSharedFiles(const QList<mx::SharedFile> &files)
{
    // [i2p-616] the core keeps one file per eD2k hash; the Connection Test counts shared files, as the local API does
    m_copies.clear();
    for (const mx::SharedFile &f : files)
        if (f.hashes.ed2k.size() == 16 && f.size > 0) ++m_copies[f.hashes.ed2k];
    m_core->setSharedFiles(files);
}

bool Ed2kPlugin::startUploadNow(const QString &uploadId)
{
    return primary() && m_core->uploads() && m_core->uploads()->startUploadNow(uploadId);
}

bool Ed2kPlugin::setUploadPriority(const QString &uploadId, int priority)
{
    return primary() && m_core->uploads() && m_core->uploads()->setUploadPriority(uploadId, priority);
}

void Ed2kPlugin::cancelUpload(const QString &uploadId)
{
    if (primary() && m_core->uploads()) m_core->uploads()->cancelUpload(uploadId);
}

// ---- [diag-1] Connection Test
QList<mx::MemoryUse> Ed2kPlugin::memoryUse() const
{
    return m_core ? m_core->memoryUse() : QList<mx::MemoryUse>();
}

mx::PluginDiagnostics Ed2kPlugin::diagnostics() const
{
    mx::PluginDiagnostics d;
    d.valid = true;
    if (!m_started) return d;
    mx::PortBinding tcp;
    tcp.proto = QStringLiteral("TCP");
    tcp.port = m_core->tcpPort();
    tcp.ok = m_core->listening();
    tcp.error = m_core->tcpBindError();
    tcp.purpose = MX_TR("eD2k peers");
    d.bindings << tcp;
    mx::PortBinding udp;
    udp.proto = QStringLiteral("UDP");
    udp.port = m_core->udpLocalPort() ? m_core->udpLocalPort() : m_core->wantedUdpPort();
    udp.ok = m_core->udpLocalPort() != 0;
    udp.error = m_core->udpBindError();
    udp.purpose = MX_TR("eD2k client UDP and Kad");
    d.bindings << udp;
    ServerManager *sm = m_core->servers();
    ServerConnection *c = sm ? sm->current() : nullptr;
    if (c) {
        const QString name = c->info().name.isEmpty() ? c->id() : c->info().name;
        if (c->lowId()) {
            d.tcpIn = mx::Reach::No;
            d.tcpEvidence = MX_TT("server %1 assigned a LowID (%2): it could not connect back to TCP port %3").user(name).num(c->clientId()).num(tcp.port);
        } else {
            d.tcpIn = mx::Reach::Yes;
            d.tcpEvidence = MX_TT("server %1 assigned a HighID").user(name);
        }
        if (c->reportedIp()) {
            d.externalAddress = ipToString(c->reportedIp());
            d.externalSeenBy = MX_TT("eD2k server %1").user(name);
        }
        d.items << mx::DiagItem{QStringLiteral("ed2k.id"), MX_TT("Client ID"), c->lowId() ? mx::DiagLevel::Limited : mx::DiagLevel::Ok,
                                mx::TypedText::outside(c->lowId() ? QStringLiteral("LowID") : QStringLiteral("HighID")),   // the protocol's words
                                MX_TT("%1 on %2").num(c->clientId()).user(name),
                                c->lowId() ? MX_TT("A LowID means the server could not open a connection to your TCP port %1. You can still download, "
                                                            "but not from other LowID users, and you get fewer sources.").num(tcp.port)
                                           : mx::TypedText()};
        // [kad-4] whether the server has the shared files (a LowID user's are offered too), and with a LowID whether
        // anyone came through the server: the only way in for eD2k peers while Kad has no buddy
        // [i2p-616] in shared files: a file shared under two paths counts twice, as in Shared Files and the local API
        const int offerable = sm->offerableCount(m_copies), offered = sm->offeredCount(m_copies);
        // [share-ed2k] B5 the server's limit leaves files out: said, and the row is LIMITED. The limit counts files at
        // the server, one per eD2k hash
        const int cap = sm->fileCap();
        const bool capped = cap > 0 && sm->offerableCount() > cap && sm->offeredCount() >= cap;
        QList<mx::TypedText> details;
        if (capped) details << /*: Connection Test, eD2k: the server's limit of files per user (its soft or hard limit) */
                               MX_TN("the server takes at most %n file of one user", "the server takes at most %n files of one user", cap);
        if (c->lowId()) details << /*: Connection Test, eD2k: the server asked this LowID user to connect to someone who wants a file */
                                   MX_TN("%n callback request this session", "%n callback requests this session", sm->callbackRequests());
        d.items << mx::DiagItem{QStringLiteral("ed2k.offer"), MX_TT("Shared files on the server"),
                                capped ? mx::DiagLevel::Limited : offered > 0 || offerable == 0 ? mx::DiagLevel::Ok : mx::DiagLevel::Unknown,
                                /*: Connection Test, eD2k. %1: files offered to the server so far; %n: the shared files that can be offered */
                                MX_TN("%1 of %n file offered", "%1 of %n files offered", offerable).num(offered),
                                details.isEmpty() ? mx::TypedText() : mx::typedList(details),
                                c->lowId() ? MX_TT("The server lists your shared files for those who search, 200 more a minute. With a LowID others reach you "
                                                   "only through the server: it asks you to connect to them (a callback request). That fails when they have "
                                                   "a LowID too.")
                                           : MX_TT("The server lists your shared files for those who search, 200 more a minute.")};
    } else if (m_core->kadState().running && m_core->kadState().connected) {
        d.tcpIn = m_core->kadState().tcpFirewalled ? mx::Reach::No : mx::Reach::Yes;
        d.tcpEvidence = MX_TT("Kad firewall check");
    }
    if (m_core->kadState().running && m_core->kadState().udpChecked) {
        d.udpIn = m_core->kadState().udpOpen ? mx::Reach::Yes : mx::Reach::No;
        d.udpEvidence = MX_TT("Kad UDP firewall test on the shared UDP port");
    }
    {   // [enc-1] eMule protocol obfuscation
        int obf = 0, all = 0;
        m_core->obfuscationCounts(&obf, &all);
        mx::DiagItem e;
        e.id = QStringLiteral("ed2k.encryption");
        e.check = MX_TT("Obfuscation");
        const mx::TypedText mode = !m_core->cryptSupported() ? MX_TT("off")
                                   : m_core->cryptRequired() ? MX_TT("required") : MX_TT("on");
        if (!m_core->cryptSupported()) {
            e.level = mx::DiagLevel::Off;
            e.result = MX_TT("Off");
        } else {
            e.level = (c || all > 0) ? mx::DiagLevel::Ok : mx::DiagLevel::Unknown;
            e.result = c ? (c->obfuscated() ? MX_TT("Server link obfuscated") : MX_TT("Server link plain"))
                         : MX_TT("No server");
        }
        e.details = /*: Connection Test, eD2k, Obfuscation. %1: the mode (preferred, required); %n: peer connections that are obfuscated; %2: all peer connections ("12 peer connections") */ MX_TN("obfuscation %1, %n of %2 obfuscated", "obfuscation %1, %n of %2 obfuscated", obf).arg(mode).arg(mx::typedNoun(all, MX_TR("peer connection")));
        e.explain = MX_TT("eMule protocol obfuscation hides the content of eD2k connections from simple filtering by a provider. "
                                   "Servers without an obfuscation port and peers whose user hash is unknown are reached plain unless "
                                   "obfuscation is required. It does not hide your IP address and it is not anonymity.");
        d.items << e;
    }
    d.connectAttempts = -1;
    return d;
}

// [share-ed2k] point 6 the Connection Test looks and asks; it does not log in again on its own. A new login dropped
// the connection, cleared what the server had of our files (offered again, 200 a minute: 1,150 files took 6 minutes)
// and brought a new LowID that those who had the old one could not call back. What the recheck is for stays: after
// the user opened the port (router, firewall) the server's check at login is the only way to a HighID. So it logs
// in again when there is a sign that the port is open now: Kad's TCP check (the same port) found it open, at once or
// in the next 10 minutes (Test Now starts Kad's check too), or the TCP port is another one than at the login.
void Ed2kPlugin::recheckConnectivity()
{
    ServerManager *sm = m_core->servers();
    ServerConnection *c = sm ? sm->current() : nullptr;
    if (!c || !c->lowId()) return;
    if (reconnectIfPortOpen()) return;
    m_core->log(QStringLiteral("connection test: LowID kept, nothing shows that the TCP port is reachable now; "
                               "logging in again when Kad finds it open"));
    m_recheckUntil.start();
    if (!m_recheckWatch) {
        m_recheckWatch = new QTimer(this);
        m_recheckWatch->setInterval(2000);
        connect(m_recheckWatch, &QTimer::timeout, this, [this] {
            if (!m_recheckUntil.isValid() || m_recheckUntil.elapsed() > 10 * 60 * 1000 || reconnectIfPortOpen()) m_recheckWatch->stop();
        });
    }
    m_recheckWatch->start();
}

bool Ed2kPlugin::reconnectIfPortOpen()
{
    ServerManager *sm = m_core->servers();
    ServerConnection *c = sm ? sm->current() : nullptr;
    if (!c || !c->lowId()) return true;   // nothing to do any more
    const KadState &k = m_core->kadState();
    const bool kadOpen = k.running && k.connected && !k.tcpFirewalled;
    const bool portChanged = c->property("mxLoginTcpPort").isValid() && c->property("mxLoginTcpPort").toUInt() != m_core->tcpPort();
    if (!kadOpen && !portChanged) return false;
    m_core->log(kadOpen ? QStringLiteral("connection test: Kad found the TCP port open, logging in again for a HighID")
                        : QStringLiteral("connection test: the TCP port changed since the login, logging in again"));
    sm->reconnectCurrent();   // the server checks our port again at login
    return true;
}

// A new TCP mapping while we are LowID: log in again, the server then sees the open port
void Ed2kPlugin::portMappingChanged(const mx::PortMapping &m)
{
    if (m.proto != QLatin1String("TCP") || m.result != mx::PortMapping::Mapped || m.internalPort != m_core->tcpPort()) return;
    ServerManager *sm = m_core->servers();
    ServerConnection *c = sm ? sm->current() : nullptr;
    if (!c || !c->lowId() || m_reconnectedForMapping) return;
    m_reconnectedForMapping = true;
    QTimer::singleShot(2000, this, [this] {
        ServerManager *sm = m_core->servers();
        if (sm && sm->current() && sm->current()->lowId()) sm->reconnectCurrent();
    });
}

} // namespace mx::ed2k

namespace mx {
QList<mx::NetworkPlugin *> createEd2kPlugins(QObject *parent)
{
    auto *ed2k = new mx::ed2k::Ed2kPlugin(parent);
    auto *kad = new mx::ed2k::kad::KadPlugin(ed2k->sharedCore(), parent);
    return {ed2k, kad};
}
} // namespace mx

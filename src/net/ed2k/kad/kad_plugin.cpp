// SPDX-License-Identifier: GPL-3.0-or-later
#include "kad_plugin.h"

#include <QtCore/QTimer>

#include "../ed2k_io.h"
#include "../ed2k_opcodes.h"
#include "../ed2k_peer.h"
#include "../ed2k_plugin_impl.h"
#include "../ed2k_server.h"
#include "../ed2k_upload.h"
#include "../ed2k_util.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QHostInfo>

#include "mx/log_text.h"
#include "mx/net_policy.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>

namespace mx::ed2k::kad {

// [small-604] #56 over https (the same file as over http until 6.02; 2026-12-15: v2, 195 contacts, renewed daily).
// www.alldivx.de/nodes/nodes.dat is no fallback any more: it answers, but the file dates from 31 March 2011
static const char *const kDefaultNodesUrls[] = {
    "https://upd.emule-security.org/nodes.dat",
};

// [kad-616] the buddy link's times. As eMule: the firewalled side pings every 10 minutes (ClientList.cpp ProcessKadList,
// MFC 564-569); eMule itself lets the link go after 15 minutes and 40 s without a byte either way (CONNECTION_TIMEOUT
// plus 15 minutes for a buddy, ListenSocket.cpp CheckTimeOut 139-147), so our ping every 10 keeps its side open. Ours
// goes after 30 minutes without a byte from the other side: eMule answers only every second ping (one in 20 minutes,
// ListenSocket.cpp OP_BUDDYPING 1401-1418), a link to a buddy that is gone does not stay. A served node's pings are
// answered at most every 3 minutes. Shorter in tests only.
static qint64 s_buddyPingMs = 10 * 60 * 1000;
static qint64 s_buddySilenceMs = 30 * 60 * 1000;
static qint64 s_buddyPongGapMs = 3 * 60 * 1000;

// [kad-616] r4 a connection the Kad side opened or kept for itself and needs no more: closed, unless an upload or a
// download of ours runs on it (a source takes the open connection of its client, Ed2kCore::connectedPeer; a client may
// ask for a slot on it). That one stays as an ordinary connection and ends by the usual rules. True: it was closed
static bool letGo(PeerConnection *p, const QString &why)
{
    if (!p) return false;
    if (p->inUse()) {
        p->releaseKeep();
        return false;
    }
    p->close(why);
    return true;
}

void KadPlugin::setBuddyTimesForTests(qint64 pingMs, qint64 silenceMs, qint64 pongGapMs)
{
    s_buddyPingMs = pingMs;
    s_buddySilenceMs = silenceMs;
    s_buddyPongGapMs = pongGapMs;
}

KadPlugin::KadPlugin(std::shared_ptr<Ed2kCore> core, QObject *parent) : mx::NetworkPlugin(parent), m_core(std::move(core))
{
    m_clock.start();
    m_tick.setInterval(1000);
    connect(&m_tick, &QTimer::timeout, this, &KadPlugin::onTick);
    Ed2kCore *c = m_core.get();
    connect(c, &Ed2kCore::kadDatagram, this, &KadPlugin::onKadDatagram);
    connect(c, &Ed2kCore::kadTcpPacket, this, &KadPlugin::onKadTcp);
    connect(c, &Ed2kCore::peerHandshake, this, &KadPlugin::onPeerHandshake);
    connect(c, &Ed2kCore::sourcesFound, this, [this](const QString &id, const QList<mx::SearchSource> &list) {
        QList<mx::SearchSource> mine;
        for (const mx::SearchSource &s : list) if (s.net == mx::Net::Kad) mine << s;
        if (!mine.isEmpty()) emit sourcesFound(id, mine);
    });
    // engine-wide signals while the ED2K facade is not running
    connect(c, &Ed2kCore::hashesLearned, this, [this](const QString &id, const mx::FileHashes &h) { if (primary()) emit hashesLearned(id, h); });
    connect(c, &Ed2kCore::hashSetLearned, this, [this](const QString &id, const QString &k, qint64 u, const QList<QByteArray> &hs) {
        if (primary()) emit hashSetLearned(id, k, u, hs);
    });
    connect(c, &Ed2kCore::uploadChanged, this, [this](const mx::TransferInfo &t) { if (primary()) emit uploadChanged(t); });
    connect(c, &Ed2kCore::uploadFinished, this, [this](const QString &id) { if (primary()) emit uploadFinished(id); });
    connect(c, &Ed2kCore::logMessage, this, [this](const QString &t) { if (primary()) emit logMessage(t); });
}

KadPlugin::~KadPlugin()
{
    if (m_started) stop();
}

bool KadPlugin::primary() const
{
    return m_core->facadeActive(Ed2kCore::FacadeKad) && !m_core->facadeActive(Ed2kCore::FacadeEd2k);
}

qint64 KadPlugin::kadNowSecs() const { return QDateTime::currentSecsSinceEpoch(); }

void KadPlugin::init(const mx::PluginContext &ctx)
{
    m_ctx = ctx;
    if (!m_core->initialized()) {
        // the engine keeps its state (user hash, re-ask registry, server.met) in the eD2k data dir
        mx::PluginContext c = ctx;
        c.dataDir = !ctx.profileDir.isEmpty() ? QDir(ctx.profileDir).filePath(QStringLiteral("ed2k"))
                                              : QDir(ctx.dataDir).filePath(QStringLiteral("ed2k"));
        m_core->init(c);
    }
    m_cfg.dataDir = !ctx.dataDir.isEmpty() ? ctx.dataDir : QDir(ctx.profileDir).filePath(QStringLiteral("kad"));
    QDir().mkpath(m_cfg.dataDir);
    m_inited = true;
}

QStringList KadPlugin::bootstrapSetting() const
{
    const QVariant v = m_core->cfg().get(QStringLiteral("kad/bootstrapNodes"), QStringList());
    QStringList l = v.toStringList();
    if (l.isEmpty() && v.typeId() == QMetaType::QString) l = v.toString().split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts);
    return l;
}

void KadPlugin::start()
{
    if (!m_inited || m_started) return;
    {   // [net-2] Kad is UDP only: off while a proxy is set, and without the chosen adapter
        const mx::netpolicy::Verdict v = mx::netpolicy::verdict(mx::Net::Kad, m_core->ctx().settings);
        if (!v.allowed) {
            emit logMessage(v.logReason);   // [iss-10] the adapter marked
            return;
        }
    }
    m_started = true;
    ++m_run;   // [kad-616] r6
    const Config &cfg = m_core->cfg();
    // [engine-3] both keys are (hidden) schema entries now, so a nested fallback would never apply
    m_cfg.allowLan = cfg.b(QStringLiteral("kad/allowLan"), false) || cfg.b(QStringLiteral("ed2k/allowLan"), false);
    m_cfg.allowSameIp = cfg.b(QStringLiteral("kad/allowSameIp"), false);
    m_cfg.storeIndex = cfg.b(QStringLiteral("kad/storeIndex"), true);
    m_cfg.firewallChecks = cfg.b(QStringLiteral("kad/firewallChecks"), true);
    m_cfg.forceTcpFirewalled = cfg.b(QStringLiteral("kad/forceFirewalled"), false);
    m_cfg.forceUdpFirewalled = cfg.b(QStringLiteral("kad/forceUdpFirewalled"), false);
    m_cfg.publish = cfg.b(QStringLiteral("kad/publish"), true);
    m_cfg.buddies = cfg.b(QStringLiteral("kad/buddies"), true);
    m_cfg.findBuddyDelaySecs = qBound(1, cfg.i(QStringLiteral("kad/findBuddyDelay"), 300), 3600);
    m_cfg.maxPacketsPerSec = qBound(10, cfg.i(QStringLiteral("kad/maxPacketsPerSec"), 80), 1000);
    m_core->acquire(Ed2kCore::FacadeKad);
    if (!m_node) {
        m_node = std::make_unique<KadNode>(this, m_cfg);
        m_node->setMapWatched(m_mapWatched);   // [maps-1]
        connect(m_node.get(), &KadNode::searchHits, this, &NetworkPlugin::searchHits);
        connect(m_node.get(), &KadNode::searchDone, this, &NetworkPlugin::searchDone);
        connect(m_node.get(), &KadNode::sourcesFound, this, &KadPlugin::onSources);
        connect(m_node.get(), &KadNode::logMessage, this, &NetworkPlugin::logMessage);
        // [res-1] KadNode::incomingSearches (keyword requests answered from the index this node keeps for the network,
        // not from our files) is not the "spm" figure: a Kad search for our files is answered by other nodes
        // [share-kad] the per-lookup store lines: debug only (QT_LOGGING_RULES="mx.ed2k.debug=true")
        connect(m_node.get(), &KadNode::debugMessage, this, [](const QString &t) { qCDebug(lcEd2k).noquote() << "Kad:" << t; });
        connect(m_node.get(), &KadNode::statusChanged, this, [this] { syncState(); emit statusChanged(status()); });
    }
    m_core->caps().kadPort = m_core->udpLocalPort();
    m_core->caps().kadVersion = KADEMLIA_VERSION;
    m_core->deobfuscator = [this](quint32 ip, const QByteArray &raw) { return m_node->deobfuscate(ip, raw); };
    m_core->kadBuddyCallback = [this](const PeerDescriptor &p, const QByteArray &fileHash) {
        return m_node && m_node->sendCallbackRequest(p.buddyIp, p.buddyPort, p.buddyId, fileHash);
    };
    m_node->start();
    for (const QString &hp : bootstrapSetting()) addServer(hp, QString());
    m_fetchedThisSession = false;
    if (m_node->contacts() < 20 && cfg.b(QStringLiteral("kad/autoBootstrap"), true)) fetchNodesDat();
    m_tick.start();
    syncState();
    emit statusChanged(status());
}

void KadPlugin::stop()
{
    if (!m_started) return;
    m_started = false;
    m_tick.stop();
    if (m_node) m_node->stop();
    // [kad-616] r4 a transfer on a link goes on (letGo); the links are no longer ours either way
    // r5: a link that stays (a transfer on it) no longer reports to us: its later close must not touch a buddy connect of
    // a new session (the closed handler reset m_buddyConnecting)
    if (m_buddyPc && !letGo(m_buddyPc, QStringLiteral("Kad stopped"))) m_buddyPc->disconnect(this);
    if (m_servedBuddyPc && !letGo(m_servedBuddyPc, QStringLiteral("Kad stopped"))) m_servedBuddyPc->disconnect(this);
    m_buddyPc = nullptr;
    m_servedBuddyPc = nullptr;
    m_buddyConnecting = false;
    m_expectBuddyHash.clear();   // [kad-616] r6 a node asking us to be its buddy asked this run, not the next
    m_core->deobfuscator = nullptr;
    m_core->kadBuddyCallback = nullptr;
    LocalCaps &caps = m_core->caps();
    caps.kadPort = 0;
    caps.kadVersion = 0;
    caps.buddyIp = 0;
    caps.buddyPort = 0;
    caps.directCallback = false;
    m_core->kadState() = KadState();
    m_core->release(Ed2kCore::FacadeKad);
    emit statusChanged(status());
}

void KadPlugin::syncState()
{
    if (!m_node) return;
    KadState &k = m_core->kadState();
    k.running = m_started && m_node->running();
    k.connected = m_node->connected();
    k.tcpFirewalled = m_node->firewalled();
    k.directCallback = m_node->directCallbackPossible();   // [iss-11] N1
    k.ip = m_node->kadIp() ? kadIpToEd2k(m_node->kadIp()) : 0;
    {   // [diag-1] the eD2k facade reports the shared UDP socket's reachability from this
        const KadNode::FirewallInfo f = m_node->firewallInfo();
        k.udpChecked = f.checksOn && f.udpVerdict != KadNode::FirewallInfo::Udp::None;   // [kad-4] as Kad's own row
        k.udpOpen = k.udpChecked && f.udpVerdict == KadNode::FirewallInfo::Udp::Open;
    }
    LocalCaps &caps = m_core->caps();
    const bool useBuddy = k.tcpFirewalled && m_node->hasBuddy();
    caps.buddyIp = useBuddy ? m_node->buddyIp() : 0;
    caps.buddyPort = useBuddy ? m_node->buddyPort() : 0;
    caps.directCallback = m_node->directCallbackPossible();
}

void KadPlugin::onTick()
{
    if (!m_started || !m_node) return;
    m_node->tick();
    ++m_tickCount;
    const qint64 now = m_clock.elapsed();
    // [kad-616] reachable for TCP now: the buddy is let go, as eMule does (ClientList.cpp ProcessKadList, MFC 594-623:
    // not firewalled, or UDP open and verified). Only the TCP verdict here: our UDP verdict reads open again during the
    // first minutes of each hourly re-test (aMule's rule), and a buddy dropped then costs every stored entry
    if (m_buddyPc && m_buddyPc->isOpen() && m_node->running() && !m_node->firewalled()) {
        // [kad-616] r4 a transfer on it goes on (letGo): the link is no longer the buddy all the same
        const QPointer<PeerConnection> p = m_buddyPc;
        if (!letGo(p, QStringLiteral("buddy no longer needed: we can be reached")) && p == m_buddyPc) {
            p->disconnect(this);   // r5 its later close is not ours (it reset m_buddyConnecting of the next buddy connect)
            m_buddyPc = nullptr;
            m_node->buddyLost();
            syncState();
        }
    }
    if (m_buddyPc && m_buddyPc->isOpen() && now >= m_buddyPingAtMs) {
        m_buddyPc->send(PROT_EMULE, OP_BUDDYPING);
        m_buddyPingAtMs = now + s_buddyPingMs;
    }
    if (!m_expectBuddyHash.isEmpty() && now > m_expectBuddyUntilMs) m_expectBuddyHash.clear();
    // still not connected a minute after start: try a downloaded nodes.dat (once per session)
    if (m_tickCount % 30 == 0 && !m_node->connected() && !m_fetchedThisSession && !m_fetching
        && m_core->cfg().b(QStringLiteral("kad/autoBootstrap"), true) && m_tickCount >= 60)
        fetchNodesDat();
    syncState();
    const QString text = status().statusText;
    if (m_tickCount % 5 == 0 || text != m_lastStatusText) {
        m_lastStatusText = text;
        emit statusChanged(status());
    }
}

void KadPlugin::onKadDatagram(quint32 ip, quint16 port, const QByteArray &plain, bool obfuscated, quint32 rk, quint32 sk)
{
    if (!m_started || !m_node) return;
    const bool valid = obfuscated && rk != 0 && rk == m_node->verifyKeyFor(ip);
    m_node->handleDatagram(ip, port, plain, obfuscated, valid, sk);
}

void KadPlugin::kadSendDatagram(quint32 ed2kIp, quint16 port, const QByteArray &bytes)
{
    m_core->sendUdp(ed2kIp, port, bytes);
}

quint8 KadPlugin::kadCryptOptions() const
{
    return quint8((m_core->cryptSupported() ? 1 : 0) | (m_core->cryptRequested() ? 2 : 0) | (m_core->cryptRequired() ? 4 : 0));
}

// ---------------------------------------------------------------- nodes.dat download
void KadPlugin::fetchNodesDat()
{
    if (m_fetching) return;
    m_fetchQueue.clear();
    const Config &cfg = m_core->cfg();
    QString url = cfg.str(QStringLiteral("kad/nodesDatUrl"), QString()).trimmed();
    if (!url.isEmpty()) m_fetchQueue << url;
    for (const char *u : kDefaultNodesUrls) if (!m_fetchQueue.contains(QLatin1String(u))) m_fetchQueue << QLatin1String(u);
    m_fetchedThisSession = true;
    fetchNext();
}

void KadPlugin::fetchNext()
{
    if (!m_started || m_fetchQueue.isEmpty()) { m_fetching = false; return; }
    m_fetching = true;
    const QString url = m_fetchQueue.takeFirst();
    QNetworkRequest req{QUrl(url)};
    req.setTransferTimeout(20000);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("OctoMX"));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply *r = m_core->getList(req);   // [iss-11] tests: only from this computer
    if (!r) { fetchNext(); return; }
    connect(r, &QNetworkReply::downloadProgress, r, [r](qint64 got, qint64) { if (got > 2 * 1024 * 1024) r->abort(); });
    connect(r, &QNetworkReply::finished, this, [this, r, url] {
        r->deleteLater();
        int n = 0;
        if (r->error() == QNetworkReply::NoError && m_node && m_started) {
            const QByteArray data = r->readAll();
            n = m_node->loadNodesDat(data, url);
        } else {
            emit logMessage(QStringLiteral("nodes.dat download from %1 failed: %2").arg(userText(url), r->errorString()));
        }
        ++m_nodesFetches;
        if (n > 0) { m_fetching = false; m_fetchQueue.clear(); return; }
        fetchNext();
    });
}

// ---------------------------------------------------------------- [diag-1] Connection Test
QList<mx::MemoryUse> KadPlugin::memoryUse() const
{
    return m_node ? m_node->memoryUse() : QList<mx::MemoryUse>();
}

mx::PluginDiagnostics KadPlugin::diagnostics() const
{
    mx::PluginDiagnostics d;
    d.valid = true;
    if (!m_started || !m_node || !m_node->running()) return d;
    mx::PortBinding udp;
    udp.proto = QStringLiteral("UDP");
    udp.port = m_core->udpLocalPort() ? m_core->udpLocalPort() : m_core->wantedUdpPort();
    udp.ok = m_core->udpLocalPort() != 0;
    udp.error = m_core->udpBindError();
    udp.purpose = MX_TR("Kad and eD2k client UDP");
    d.bindings << udp;
    mx::PortBinding tcp;
    tcp.proto = QStringLiteral("TCP");
    tcp.port = m_core->tcpPort();
    tcp.ok = m_core->listening();
    tcp.error = m_core->tcpBindError();
    tcp.purpose = MX_TR("Kad firewall check, eD2k peers");
    d.bindings << tcp;
    const KadNode::FirewallInfo f = m_node->firewallInfo();
    if (!f.checksOn) {
        d.tcpEvidence = d.udpEvidence = MX_TT("Kad firewall checks are switched off");
    } else {
        if (f.tcpAcks >= 2) {
            d.tcpIn = mx::Reach::Yes;
            d.tcpEvidence = MX_TN("Kad firewall check: %n node connected back", "Kad firewall check: %n nodes connected back", f.tcpAcks);
        } else if (f.tcpChecked) {
            d.tcpIn = m_node->firewalled() ? mx::Reach::No : mx::Reach::Yes;
            d.tcpEvidence = m_node->firewalled() ? MX_TN("Kad firewall check: %n node answered, none could connect back", "Kad firewall check: %n nodes answered, none could connect back", f.tcpAnswers)
                                                 : MX_TT("Kad firewall check passed");
        } else {
            d.tcpEvidence = MX_TN("Kad firewall check running (%1 of %n answer)", "Kad firewall check running (%1 of %n answers)", f.tcpNeeded).num(f.tcpAnswers);
        }
        // [kad-4] the verdict, and whether it is this test's or (a new test runs) the last one's. Before, a report taken
        // right after Test Now (which starts a new test) said "running (0 of 2)" and Unknown though the test before had
        // a verdict, and a test that ended firewalled (aMule's "verified" is also set then) said "packet arrived", Yes.
        using V = KadNode::FirewallInfo::Udp;
        if (f.udpVerdict == V::None) {
            d.udpEvidence = MX_TT("Kad UDP firewall test running (%1 of %2)").num(f.udpFinished).num(f.udpNeeded);
        } else {
            d.udpIn = f.udpVerdict == V::Open ? mx::Reach::Yes : mx::Reach::No;
            const mx::TypedText verdict = f.udpVerdict == V::Open ? MX_TT("open")
                                          : f.udpVerdict == V::Firewalled ? MX_TT("firewalled")
                                                                          : MX_TT("timed out, treated as firewalled");
            if (f.udpVerdictIsOld)
                d.udpEvidence = /*: Connection Test, Kad. %1, %2: tests finished of those needed; %3: the last result (open, firewalled, timed out ...) */
                    MX_TT("Kad UDP firewall test running again (%1 of %2), last result: %3").num(f.udpFinished).num(f.udpNeeded).arg(verdict);
            else if (f.udpVerdict == V::Open)
                d.udpEvidence = MX_TT("Kad UDP firewall test packet arrived");
            else
                d.udpEvidence = /*: Connection Test, Kad. %1: the result (firewalled, timed out ...) */
                    MX_TT("Kad UDP firewall test: %1, tested again every hour").arg(verdict);
        }
    }
    if (m_node->kadIp()) {
        d.externalAddress = kadIpToString(m_node->kadIp());
        d.externalSeenBy = MX_TT("Kad nodes");
    }
    d.externalUdpPort = m_node->externalPort();
    if (d.externalUdpPort > 0 && d.externalUdpPort != udp.port)
        d.items << mx::DiagItem{QStringLiteral("kad.extport"), MX_TT("External UDP port"), mx::DiagLevel::Limited,
                                mx::TypedText::outside(QString::number(d.externalUdpPort)),   // a port number, as it is
                                MX_TT("internal %1").num(udp.port),
                                MX_TT("Kad nodes see your UDP port %1 as %2: the router translates the port, so it is not forwarded. "
                                               "Forward UDP port %1 to this computer (or enable UPnP).").num(udp.port).num(d.externalUdpPort)};
    d.dhtNodes = m_node->contacts();
    d.dhtReplies = int(qMin<quint64>(m_node->counters().packetsIn, 0x7fffffff));
    d.items << mx::DiagItem{QStringLiteral("kad.buddy"), MX_TT("Buddy"), mx::DiagLevel::Ok,
                            m_node->hasBuddy() ? MX_TT("Yes") : MX_TT("No"),
                            // [share-kad] searches (lookups) and requests (nodes asked) apart; failed connects counted
                            m_node->firewalled() ? MX_TT("firewalled users need one to be reached; searches %1, requests %2, offers %3, connects failed %4")
                                                       .num(qint64(m_node->counters().buddySearches)).num(qint64(m_node->counters().buddyRequests))
                                                       .num(qint64(m_node->counters().buddyOffers)).num(qint64(m_node->counters().buddyConnectFailures))
                                                 : MX_TT("not needed"), mx::TypedText()};
    // [iss-11] how far publishing is, and what runs: for a firewalled user everything hangs on the buddy
    // [lang-1] numbers as numbers; the lookup kinds are protocol names (as they are)
    const QString lookups = m_node->lookupSummary();
    // [share-kad] firewalled without a buddy (and no direct callback) nothing is published, as in eMule: the row says so
    // first, and a found keyword entry from before is no way to us
    const bool waitsForBuddy = m_node->publishWaitsForBuddy() && m_node->sharedFileCount() > 0;
    // [kad-616] r6 copies (library paths), as the eD2k row counts them: a file under two paths is one Kad entry, two here
    int copies = 0, copiesPublished = 0;
    for (auto it = m_copies.cbegin(); it != m_copies.cend(); ++it) {
        copies += it.value();
        if (m_node->filePublished(it.key())) copiesPublished += it.value();
    }
    d.items << mx::DiagItem{QStringLiteral("kad.publish"), MX_TT("Published"), waitsForBuddy ? mx::DiagLevel::Limited : mx::DiagLevel::Ok,
                            MX_TT("%1, %2").arg(MX_TN("%1 of %n file", "%1 of %n files", copies).num(copiesPublished))
                                .arg(MX_TN("%1 of %n keyword", "%1 of %n keywords", m_node->publishedKeywordCount()).num(m_node->storedKeywordCount())),
                            // [share-kad] the buddy counts moved to the Buddy row; here the stores (lookups that ended)
                            waitsForBuddy ? MX_TT("your port is closed and no buddy was found yet: nothing is published, nobody can download from you over Kad")
                            : lookups.isEmpty() ? MX_TT("lookups: none; stores %1, unanswered %2").num(qint64(m_node->counters().storesDone)).num(qint64(m_node->counters().storesUnanswered))
                                              : MX_TT("lookups: %1; stores %2, unanswered %3").user(lookups).num(qint64(m_node->counters().storesDone)).num(qint64(m_node->counters().storesUnanswered)),
                            MX_TT("Files and keywords Kad nodes hold for you now: a file's entry lasts 5 hours, a keyword's 24 hours, and each is "
                                  "renewed before it ends. Firewalled, nothing is published while there is no buddy (as in eMule).")};
    {   // [enc-1] Kad 2 packet obfuscation (contacts of version 6 and later; always on, as in eMule)
        const KadCounters &k = m_node->counters();
        const quint64 inAll = k.obfuscatedIn + k.plainIn;
        mx::DiagItem e{QStringLiteral("kad.encryption"), MX_TT("Obfuscation"),
                       k.packetsOut > 0 ? mx::DiagLevel::Ok : mx::DiagLevel::Unknown,
                       MX_TN("%1 of %n packet sent obfuscated", "%1 of %n packets sent obfuscated", qint64(k.packetsOut)).num(qint64(k.obfuscatedOut)),
                       /*: Connection Test, Kad, Obfuscation. %n: Kad packets received obfuscated; %1: all Kad packets received */ MX_TN("%n of %1 received", "%n of %1 received", qint64(k.obfuscatedIn)).num(qint64(inAll)),
                       MX_TT("Kad packets to contacts whose Kad ID is known are obfuscated (eMule Kad 2); bootstrap and "
                                      "first contact packets are plain. This hides the content from simple filtering, not your IP address.")};
        d.items << e;
    }
    return d;
}

void KadPlugin::recheckConnectivity()
{
    if (m_node && m_node->running()) m_node->recheckFirewall();
}

void KadPlugin::portMappingChanged(const mx::PortMapping &m)
{
    if (m.result != mx::PortMapping::Mapped || m_recheckedForMapping || !m_node || !m_node->running()) return;
    const bool ours = (m.proto == QLatin1String("UDP") && m.internalPort == m_core->udpLocalPort())
                      || (m.proto == QLatin1String("TCP") && m.internalPort == m_core->tcpPort());
    if (!ours || (!m_node->firewalled() && !m_node->udpFirewalled())) return;
    m_recheckedForMapping = true;
    QTimer::singleShot(3000, this, [this] { if (m_node && m_node->running()) m_node->recheckFirewall(); });
}

// ---------------------------------------------------------------- status / nodes list
// [share-kad] where Kad publishing stands for one file (pubview adds the common interface)
KadPublishState KadPlugin::filePublishState(const mx::SharedFile &f) const
{
    if (!m_node) {
        KadPublishState s;
        s.reason = KadPublishState::Reason::NotConnected;
        return s;
    }
    return m_node->publishState(f);
}

bool KadPlugin::fileOffered(const mx::SharedFile &f) const   // [iss-15] #41
{
    return m_started && m_node && m_node->running() && m_node->filePublished(f.hashes.ed2k);
}

// [pubview] what Kad proves: a node stored the file as a source and the entry is alive (not expired, and it still names
// the way we are reached now), or the reasons the node can tell. [kad-616] With what the node keeps per file
// (KadNode::publishState): the nodes that answered the last store, when it was made and ends, whether it names our
// buddy, when a waiting file is due, and a buddy that was lost told apart from one never found (before, every file
// said "no buddy was found yet" after each loss, and a confirmed one gave no count and no time)
mx::PublishInfo KadPlugin::publishInfo(const mx::SharedFile &f) const
{
    using mx::PublishInfo;
    using mx::PublishReason;
    using mx::PublishState;
    if (!m_started || !m_node || !m_node->running())
        return PublishInfo::make(mx::Net::Kad, PublishState::Off, PublishReason::NotConnected);
    const KadPublishState s = m_node->publishState(f, false);
    const auto at = [](qint64 secs) { return secs > 0 ? QDateTime::fromSecsSinceEpoch(secs) : QDateTime(); };
    if (s.published) {   // the same test as filePublished() and publishedFileCount()
        PublishInfo i = PublishInfo::make(mx::Net::Kad, PublishState::Confirmed,
                                          s.via == KadPublishState::Via::Buddy ? PublishReason::KadViaBuddy : PublishReason::None);
        if (s.nodes > 0) i.confirmedBy = s.nodes;
        i.since = at(s.storedAt);
        i.expires = at(s.expiresAt);
        return i;
    }
    const mx::Settings *st = m_ctx.settings;
    if (st && !st->b(mx::keys::kad::Publish))
        return PublishInfo::make(mx::Net::Kad, PublishState::Off, PublishReason::KadPublishingOff);
    if (m_node->publishWaitsForBuddy())   // [kad-616] lost or never found, whatever else holds the node back
        return m_node->buddyWasLost()
                   ? PublishInfo::make(mx::Net::Kad, PublishState::Waiting, PublishReason::KadBuddyLost)
                   : PublishInfo::make(mx::Net::Kad, PublishState::NotPossible, PublishReason::KadFirewalledNoBuddy);
    PublishInfo i = PublishInfo::make(mx::Net::Kad, PublishState::Waiting, PublishReason::KadPublishQueue);
    if (s.dueAt > kadNowSecs()) i.due = at(s.dueAt);   // a store no node answered: tried again then
    return i;
}

mx::NetworkStatus KadPlugin::status() const
{
    mx::NetworkStatus st;
    st.net = mx::Net::Kad;
    st.listenPort = m_core->udpLocalPort();
    if (!m_started || !m_node || !m_node->running()) {
        st.state = mx::ConnState::Disconnected;
        // [iss-11] loopback only; [lang-1] whole texts
        st.statusText = mx::netpolicy::loopbackOnly() ? MX_TT("Offline, restricted to this computer (MX_LOOPBACK_ONLY)") : MX_TT("Offline");
        return st;
    }
    const KadNode *n = m_node.get();
    st.state = n->connected() ? mx::ConnState::Connected : mx::ConnState::Connecting;
    st.peers = n->contacts();
    st.firewalled = n->firewalled();
    if (n->kadIp()) st.externalAddress = kadIpToString(n->kadIp());
    mx::TypedText text = n->statusTyped();   // [lang-1] review 3: typed
    if (n->connected()) {
        const quint32 users = n->estimatedUsers();
        if (users) {
            st.usersOnline = users;
            // eMule: files ≈ users × average files per user (server statistics, at least 108)
            qint64 avg = 108;
            if (ServerConnection *c = m_core->servers() ? m_core->servers()->current() : nullptr)
                if (c->info().users > 0) avg = qMax<qint64>(108, c->info().files / c->info().users);
            st.filesOnline = qint64(users) * avg;
        }
        const KadCounters &k = n->counters();
        const quint64 answered = k.answeredHello + k.answeredReq + k.answeredBootstrap + k.answeredPing + k.answeredSearch
                                 + k.answeredPublish + k.answeredFirewall + k.answeredBuddy;
        // [lang-1] review 2: whole texts with counted nouns, the node's status a text of ours
        // [iss-11] how far the shared files are on Kad; firewalled without a buddy nothing is published
        // (eMule does the same: nobody could reach us), and the line says so
        mx::TypedText publish;
        if (const int shared = n->sharedFileCount()) {
            // [iss-11] M2 said plainly whenever a firewalled user has no buddy: nobody can call us through Kad.
            // L-c only what is known: the check still running, the first buddy search not over yet
            if (n->publishWaitsForBuddy() && !n->firewallKnown())
                publish = MX_TT("shared files not published yet: checking whether others can reach you");
            else if (n->publishWaitsForBuddy() && !n->buddySearchFailed())
                publish = MX_TT("shared files not published yet: firewalled, looking for a buddy");
            else if (n->publishWaitsForBuddy())
                publish = MX_TT("shared files not published: firewalled, no buddy found (nobody can reach you through Kad)");
            else
                publish = /*: Networks, the Kad status. %n: shared files published on Kad; %1: all shared files ("12 shared files") */ MX_TN("%n of %1 published", "%n of %1 published", n->publishedFileCount()).arg(mx::typedNoun(shared, MX_TR("shared file")));
        }
        text = publish.isEmpty() ? MX_TN("%1, %n request answered", "%1, %n requests answered", qint64(answered)).arg(text)
                                 : MX_TN("%1, %n request answered, %2", "%1, %n requests answered, %2", qint64(answered)).arg(text).arg(publish);
    }
    if (mx::netpolicy::loopbackOnly()) text = MX_TT("%1, restricted to this computer (MX_LOOPBACK_ONLY)").arg(text);   // [iss-11] G-2
    st.statusText = text;
    st.rateDownBps = m_core->rateDownBps();
    st.rateUpBps = m_core->rateUpBps();
    return st;
}

QList<mx::ServerEntry> KadPlugin::servers() const
{
    QList<mx::ServerEntry> out;
    for (const QString &hp : bootstrapSetting()) {
        mx::ServerEntry e;
        e.net = mx::Net::Kad;
        e.id = hp;
        e.address = hp;
        e.name = MX_TR("Bootstrap node");
        e.isStatic = true;
        e.state = mx::ConnState::Disconnected;
        out << e;
    }
    if (m_node && m_node->routing()) {
        const auto contacts = m_node->routing()->closestContacts(m_node->id(), 4, 40, false);
        for (const Contact *c : contacts) {
            mx::ServerEntry e;
            e.net = mx::Net::Kad;
            e.address = QStringLiteral("%1:%2").arg(kadIpToString(c->ip), QString::number(c->udpPort));
            e.id = e.address;
            e.name = QStringLiteral("Kad %1").arg(c->id.toHex().left(8));
            e.state = c->type <= 2 ? mx::ConnState::Connected : (c->type == 4 ? mx::ConnState::Error : mx::ConnState::Connecting);
            // [lang-1] review 2: one whole text per case
            e.description = (c->ipVerified ? MX_TT("Kad v%1, type %2, verified, TCP %3") : MX_TT("Kad v%1, type %2, TCP %3"))
                                .num(c->version).num(c->type).num(c->tcpPort);
            e.ownDescription = true;
            out << e;
        }
    }
    return out;
}

static bool parseHostPortStr(const QString &s, QString *host, quint16 *port)
{
    const int c = int(s.lastIndexOf(QLatin1Char(':')));
    if (c <= 0) return false;
    bool ok = false;
    const uint p = s.mid(c + 1).toUInt(&ok);
    if (!ok || !p || p > 65535) return false;
    *host = s.left(c).trimmed();
    *port = quint16(p);
    return !host->isEmpty();
}

void KadPlugin::addServer(const QString &address, const QString &name)
{
    Q_UNUSED(name)
    QString host;
    quint16 port = 0;
    if (!parseHostPortStr(address.trimmed(), &host, &port)) return;
    const QString key = QStringLiteral("%1:%2").arg(host, QString::number(port));
    QStringList list = bootstrapSetting();
    if (!list.contains(key) && m_core->cfg().s) {
        list << key;
        m_core->cfg().s->setValue(QStringLiteral("kad/bootstrapNodes"), list);
        emit serversChanged();
    }
    if (!m_started || !m_node) return;
    QHostAddress a;
    if (a.setAddress(host) && a.protocol() == QAbstractSocket::IPv4Protocol) {
        m_node->addBootstrapNode(a.toIPv4Address(), port, true);
        return;
    }
    if (!mx::netpolicy::allowedTarget(host)) {   // [iss-11] tests: no name looked up that is not this computer
        emit logMessage(QStringLiteral("bootstrap node %1 not looked up: not this computer (MX_LOOPBACK_ONLY)").arg(userText(host)));
        return;
    }
    QPointer<KadPlugin> self(this);
    QHostInfo::lookupHost(host, this, [self, port](const QHostInfo &hi) {
        if (!self || !self->m_node) return;
        for (const QHostAddress &x : hi.addresses())
            if (x.protocol() == QAbstractSocket::IPv4Protocol) { self->m_node->addBootstrapNode(x.toIPv4Address(), port, true); break; }
    });
}

void KadPlugin::removeServer(const QString &id)
{
    QStringList list = bootstrapSetting();
    if (list.removeAll(id) && m_core->cfg().s) {
        m_core->cfg().s->setValue(QStringLiteral("kad/bootstrapNodes"), list);
        emit serversChanged();
    }
}

void KadPlugin::connectServer(const QString &id) { addServer(id, QString()); }

// ---------------------------------------------------------------- searches / sources
void KadPlugin::search(const mx::SearchQuery &q)
{
    QString err;
    if (!m_started || !m_node || !m_node->search(q, &err)) {
        if (m_started && !err.isEmpty()) emit logMessage(QStringLiteral("search \"%1\" not started: %2").arg(userText(q.text), err));
        QMetaObject::invokeMethod(this, [this, id = q.id] { emit searchDone(id); }, Qt::QueuedConnection);
    }
}

void KadPlugin::cancelSearch(quint32 queryId) { if (m_node) m_node->cancelSearch(queryId); }
void KadPlugin::searchFull(quint32 queryId) { if (m_node) m_node->searchFull(queryId); }   // [search-1]

void KadPlugin::findSources(const QString &downloadId, const mx::FileHashes &h, qint64 size, const QString &name)
{
    if (h.ed2k.size() != 16 || size <= 0) return;
    m_core->ensureDownload(downloadId, h, size, name);
    if (m_node) m_node->findSources(downloadId, h.ed2k, size, name);
}

void KadPlugin::stopFindSources(const QString &downloadId) { if (m_node) m_node->stopFindSources(downloadId); }

mx::RangeSource *KadPlugin::openSource(const QString &downloadId, const mx::FileHashes &h, qint64 size, const mx::SearchSource &src)
{
    if (src.net != mx::Net::Kad && src.net != mx::Net::ED2K && src.net != mx::Net::Unknown) return nullptr;
    return openEd2kSource(m_core.get(), downloadId, h, size, src);
}

bool KadPlugin::startUploadNow(const QString &uploadId)
{
    return primary() && m_core->uploads() && m_core->uploads()->startUploadNow(uploadId);
}

bool KadPlugin::setUploadPriority(const QString &uploadId, int priority)
{
    return primary() && m_core->uploads() && m_core->uploads()->setUploadPriority(uploadId, priority);
}

void KadPlugin::cancelUpload(const QString &uploadId)
{
    if (primary() && m_core->uploads()) m_core->uploads()->cancelUpload(uploadId);
}

void KadPlugin::setSharedFiles(const QList<mx::SharedFile> &files)
{
    m_copies.clear();   // [kad-616] r6 the files KadNode::setSharedFiles takes, each copy counted
    for (const mx::SharedFile &f : files)
        if (f.hashes.ed2k.size() == 16 && f.size > 0 && !f.name.isEmpty()) ++m_copies[f.hashes.ed2k];
    m_core->setSharedFiles(files);
    if (m_node) m_node->setSharedFiles(files);
}

void KadPlugin::onSources(const QString &downloadId, const QByteArray &fileHash, const QList<KadSource> &sources)
{
    Q_UNUSED(downloadId)
    QList<PeerDescriptor> list;
    for (const KadSource &s : sources) {
        PeerDescriptor d;
        d.port = s.tcpPort;
        d.userHash = s.userHash;
        d.cryptOptions = s.cryptOptions & 0x07;
        d.kadPort = s.udpPort;
        d.fileHash = fileHash;
        if (s.type == 3 || s.type == 5) {
            d.lowId = 1;
            d.buddyIp = s.buddyIp;
            d.buddyPort = s.buddyPort;
            d.buddyId = s.buddyId;
        } else {
            d.ip = s.ip;
            d.directCallback = s.type == 6;
        }
        list << d;
    }
    if (!list.isEmpty()) m_core->addSources(fileHash, list, QStringLiteral("Kad"), mx::Net::Kad);
}

// ---------------------------------------------------------------- TCP side
static PeerDescriptor descriptor(quint32 ip, quint16 port, const QByteArray &uh, quint8 crypt)
{
    PeerDescriptor d;
    d.ip = ip;
    d.port = port;
    if (uh.size() == 16) d.userHash = uh;
    d.cryptOptions = crypt & 0x07;
    return d;
}

bool KadPlugin::kadTcpFirewallCheck(quint32 ed2kIp, quint16 tcpPort, const QByteArray &userHash, quint8 cryptOptions)
{
    if (m_fwChecksRunning >= 4 || !tcpPort || !m_core->acceptableSourceIp(ed2kIp)) return false;
    // [kad-616] not for a node we are connected with (our buddy, the node we serve): a connection that is open says
    // nothing of its port, and a second one would replace the first on its side. eMule: ClientList.cpp RequestTCP
    // (MFC 662-692) refuses a client it knows that has a Kad state or a socket
    if (m_core->connectedPeer(userHash, ed2kIp, tcpPort) || m_core->connectingPeer(userHash, ed2kIp, tcpPort)) return false;   // r5 or being made
    PeerConnection *pc = m_core->connectPeerNow(descriptor(ed2kIp, tcpPort, userHash, cryptOptions), Ed2kCore::Asker::Own, "Kad firewall check");   // [iss-11] as eMule
    if (!pc) return false;
    ++m_fwChecksRunning;
    connect(pc, &PeerConnection::handshakeComplete, this, [](PeerConnection *p) {
        // the eMule way to say "your TCP port is reachable": an ACK over the connection we opened
        p->send(PROT_EMULE, OP_KAD_FWTCPCHECK_ACK);
        QPointer<PeerConnection> g(p);
        // [kad-616] r4 not under a transfer that took the connection meanwhile (letGo)
        QTimer::singleShot(5000, p, [g] { if (g) letGo(g, QStringLiteral("Kad firewall check done")); });
    });
    connect(pc, &PeerConnection::closed, this, [this](PeerConnection *, const QString &) { m_fwChecksRunning = qMax(0, m_fwChecksRunning - 1); });
    return true;
}

bool KadPlugin::kadUdpFirewallCheck(quint32 ed2kIp, quint16 tcpPort, quint16 internPort, quint16 externPort, quint32 senderKey)
{
    if (!tcpPort || !m_core->acceptableSourceIp(ed2kIp)) return false;
    // [kad-616] not a tester we are connected with (the node takes the next): eMule asks only one whose address it does
    // not know (ClientList.cpp DoRequestFirewallCheckUDP, MFC 767-784), and a second connection would replace the first
    if (m_core->connectedPeer(QByteArray(), ed2kIp, 0) || m_core->connectingPeer(QByteArray(), ed2kIp, 0)) return false;   // r5 or being made
    PeerConnection *pc = m_core->connectPeerNow(descriptor(ed2kIp, tcpPort, QByteArray(), 0), Ed2kCore::Asker::Own, "Kad UDP firewall check");   // [iss-11] as eMule
    if (!pc) return false;
    auto sent = std::make_shared<bool>(false);
    connect(pc, &PeerConnection::handshakeComplete, this, [sent, internPort, externPort, senderKey](PeerConnection *p) {
        Writer w(8);
        w.u16(internPort).u16(externPort).u32(senderKey);
        p->send(PROT_EMULE, OP_FWCHECKUDPREQ, w.data());
        *sent = true;
        QPointer<PeerConnection> g(p);
        QTimer::singleShot(20000, p, [g] { if (g) letGo(g, QStringLiteral("Kad UDP firewall check sent")); });   // [kad-616] r4
    });
    connect(pc, &PeerConnection::closed, this, [this, sent, ed2kIp, run = m_run](PeerConnection *, const QString &) {
        // r6 not into the node of a later run (its own UDP test) nor a stopped one
        if (!*sent && m_node && m_started && run == m_run) m_node->onUdpFirewallCheckFailed(ed2kIp);
    });
    return true;
}

bool KadPlugin::kadRequestBuddy(quint32 ed2kIp, quint16 tcpPort, quint16 udpPort, const QByteArray &userHash, quint8 cryptOptions)
{
    if (m_buddyPc || m_buddyConnecting || !tcpPort) return false;
    // [share-kad] every refusal is said (the node counts it and tries the next offer); no address in the line
    if (!m_core->acceptableSourceIp(ed2kIp)) {
        emit logMessage(QStringLiteral("buddy offer not taken: the address is not one we connect to"));
        return false;
    }
    // [iss-11] H1 the buddy offered itself for a short time: as eMule (TryToConnect(true, true)) past the limit
    QString why;
    PeerConnection *pc = m_core->connectPeerNow(descriptor(ed2kIp, tcpPort, userHash, cryptOptions), Ed2kCore::Asker::Own, "Kad buddy", &why);
    if (!pc) emit logMessage(QStringLiteral("buddy offer not taken: %1").arg(why));
    if (!pc) return false;
    m_buddyConnecting = true;
    m_buddyUdpPort = udpPort;
    auto handshook = std::make_shared<bool>(false);
    connect(pc, &PeerConnection::handshakeComplete, this, [this, handshook, run = m_run](PeerConnection *p) {
        *handshook = true;
        // [kad-616] r6 Kad stopped while it was in its hello, or stopped and started again: not this run's buddy (the
        // node object stays across runs, so `!m_node` never said so). This run cannot have asked for it: a second
        // connect to the same address is refused while one is being made (Ed2kCore::connectPeerNow)
        if (!m_started || run != m_run) { letGo(p, QStringLiteral("buddy not needed: Kad stopped")); return; }
        m_buddyConnecting = false;
        if (m_buddyPc || !m_node) { letGo(p, QStringLiteral("buddy not needed")); return; }   // [kad-616] r4
        m_buddyPc = p;
        p->keepOpen(s_buddySilenceMs);   // [kad-616] no upload or download on it closes it
        m_buddyPingAtMs = m_clock.elapsed() + s_buddyPingMs;
        m_node->buddyConnected(p->ip(), m_buddyUdpPort);
        syncState();
    });
    connect(pc, &PeerConnection::closed, this, [this, handshook, ed2kIp, run = m_run](PeerConnection *p, const QString &reason) {
        if (!m_started || run != m_run) return;   // [kad-616] r6 stopped, or a connect of an earlier run: no buddy state of ours
        // [iss-11] why the buddy went (the 3 hour run: who closes it, after how long)
        if (p == m_buddyPc.data()) emit logMessage(QStringLiteral("buddy connection closed: %1").arg(reason));
        if (p == m_buddyPc || !m_buddyPc) {
            m_buddyConnecting = false;
            if (p == m_buddyPc.data() && m_node) m_node->buddyLost();
            // [share-kad] closed before the handshake: the connect failed (refused, timed out, the peer hung up);
            // before, nothing was said and no other offer was tried until the next search 20 min later
            else if (!*handshook && m_node) m_node->buddyConnectFailed(ed2kIp, QStringLiteral("connection closed before the handshake (%1)").arg(reason));
            syncState();
        }
    });
    return true;
}

bool KadPlugin::kadIncomingBuddy(quint32 ed2kIp, quint16 tcpPort, const QByteArray &userHash)
{
    Q_UNUSED(tcpPort)
    if (userHash.size() != 16) return false;
    // [kad-616] the node we serve asks for a buddy: it has none, so it gave our link up (eMule searches only after its
    // buddy went: ClientList.cpp setBuddy, MFC SetFindBuddy; its link ends with its socket, UpDownClient.cpp
    // disconnected). Our side of that link goes, and the node is taken again. r4: only when the link has been silent
    // longer than one ping interval and a fifth (12 minutes): the request is one UDP datagram, its sender address can be
    // forged and its hash is in the node's hellos and source entries, so on its own it proves nothing. A node that really
    // lost its socket pings no more; one that still pings keeps the link. Not by the request's UDP key either: a valid
    // key proves the address only, and a node that has not talked to us over Kad before sends none
    if (kadHasServedBuddy() && m_servedBuddyPc->info().userHash == userHash && m_servedBuddyPc->ip() == ed2kIp
        && m_servedBuddyPc->conn() && m_servedBuddyPc->conn()->msSinceReceived() > s_buddyPingMs + s_buddyPingMs / 5)
        m_servedBuddyPc->close(QStringLiteral("the node we serve asked for a buddy again"));
    if (kadHasServedBuddy()) return false;
    m_expectBuddyHash = userHash;
    m_expectBuddyIp = ed2kIp;
    m_expectBuddyUntilMs = m_clock.elapsed() + 2 * 60 * 1000;
    return true;
}

bool KadPlugin::kadHasServedBuddy() const { return m_servedBuddyPc && m_servedBuddyPc->isOpen(); }

bool KadPlugin::kadRelayCallback(const QByteArray &checkWire, const QByteArray &fileWire, quint32 requesterHostIp, quint16 requesterTcpPort)
{
    if (!kadHasServedBuddy() || checkWire.size() != 16 || fileWire.size() != 16) return false;
    Writer w(38);
    w.bytes(checkWire).bytes(fileWire).u32(requesterHostIp).u16(requesterTcpPort);
    m_servedBuddyPc->send(PROT_EMULE, OP_CALLBACK, w.data());
    // [share-kad] we are someone's buddy: the relay is said (the node counts it); the file's first bytes only
    emit logMessage(QStringLiteral("callback relayed to the firewalled node we serve (file %1)")
                        .arg(QString::fromLatin1(KadId::fromWire(fileWire).toHash().toHex().left(8))));
    return true;
}

void KadPlugin::onPeerHandshake(PeerConnection *pc)
{
    if (!m_started || !m_node) return;
    const PeerInfo &i = pc->info();
    // [kad-616] our buddy or the node we serve connects to us again: eMule connects only when it holds no socket to us
    // (UpDownClient.cpp tryToConnect uses the one it has), and the loss of that socket ended its buddy state
    // (UpDownClient.cpp disconnected sets KadState None). It has given the old link up: it goes now (the buddy counts
    // as lost and is looked for again; the served node may ask again), not after 30 minutes of silence.
    // The limit, accepted: the user hash in a hello is not proven (only secure ident could, and eMule too gives a new
    // connection the place of the old one on that unproven hash, ClientList.cpp AttachToAlreadyKnown), so somebody
    // behind the same public address who knows the hash ends the link with one hello. A stranger elsewhere cannot (the
    // address must match), and a buddy that really connected again has given the old socket up: keeping that one would
    // only keep a link nobody relays on
    if (!pc->outgoing()) {
        auto gaveUp = [&](const QPointer<PeerConnection> &link) {
            return link && link != pc && link->isOpen() && link->ip() == pc->ip() && link->info().userHash == i.userHash;
        };
        if (gaveUp(m_buddyPc)) m_buddyPc->close(QStringLiteral("the buddy connected to us again on a new connection"));
        if (gaveUp(m_servedBuddyPc)) m_servedBuddyPc->close(QStringLiteral("the node we serve connected to us again on a new connection"));
    }
    // [kad-616] the address too: the user hash alone is anybody's to show
    if (!m_expectBuddyHash.isEmpty() && !pc->outgoing() && i.userHash == m_expectBuddyHash && pc->ip() == m_expectBuddyIp
        && m_clock.elapsed() <= m_expectBuddyUntilMs && !kadHasServedBuddy()) {
        m_servedBuddyPc = pc;
        m_expectBuddyHash.clear();
        pc->keepOpen(s_buddySilenceMs);   // [kad-616] it pings every 10 minutes; no upload or download on it closes it
        emit logMessage(QStringLiteral("we are now the Kad buddy of %1").arg(userText(pc->describe())));
    }
    if (i.kadPort && i.kadVersion > 1) m_node->bootstrapFromPeer(pc->ip(), i.kadPort, i.kadVersion);
}

void KadPlugin::onKadTcp(PeerConnection *pc, quint8 opcode, const QByteArray &payload)
{
    if (!m_started || !m_node) return;
    Reader r(payload);
    switch (opcode) {
    case OP_KAD_FWTCPCHECK_ACK:
        // [kad-2] an aMule / eMule tester that already has a connection with us sends it there, also on one we opened
        m_node->onTcpFirewallAck(pc->ip(), !pc->outgoing());
        return;
    case OP_FWCHECKUDPREQ: {
        const quint16 intern = r.u16(), ext = r.u16();
        const quint32 key = r.u32();
        if (!r.ok()) return;
        const bool known = pc->uploadRole || pc->downloadSink() != nullptr;
        m_node->answerUdpFirewallCheck(pc->ip(), intern, ext, key, known);
        return;
    }
    case OP_CALLBACK: {
        if (pc != m_buddyPc) return;   // only our buddy may tell us to connect somewhere
        const QByteArray check = r.bytes(16), file = r.bytes(16);
        const quint32 ip = r.u32();
        const quint16 tcp = r.u16();
        if (!r.ok() || !m_node->checkCallback(check, file)) {   // [kad-4] it was silent: say why nobody was called back
            m_node->noteCallback(KadNode::CallbackEvent::Dropped);   // [share-kad]
            emit logMessage(QStringLiteral("callback from the buddy dropped: %1").arg(!r.ok() ? QStringLiteral("too short")
                            : QStringLiteral("not our buddy ID or not a shared file (check %1, file %2)").arg(QString::fromLatin1(check.toHex().left(8)), QString::fromLatin1(file.toHex().left(8)))));
            return;
        }
        const quint32 ed2kIp = kadIpToEd2k(ip);
        // [share-kad] every outcome is said and counted; the file by its first bytes, no address
        const QString fileId = QString::fromLatin1(KadId::fromWire(file).toHash().toHex().left(8));
        m_node->noteCallback(KadNode::CallbackEvent::Taken);
        if (!m_core->acceptableSourceIp(ed2kIp) || !tcp) {
            m_node->noteCallback(KadNode::CallbackEvent::ConnectFailed);
            emit logMessage(QStringLiteral("Kad callback via buddy (file %1): not made, the downloader's address is not one we connect to").arg(fileId));
            return;
        }
        // [iss-11] H1 as eMule (TryToConnect(true)): past the connection limit and before the source connects
        QString why;
        PeerConnection *cb = m_core->connectPeerNow(descriptor(ed2kIp, tcp, QByteArray(), 0), Ed2kCore::Asker::Buddy, "Kad callback via buddy", &why);   // logs it
        if (!cb) {
            m_node->noteCallback(KadNode::CallbackEvent::ConnectFailed);
            emit logMessage(QStringLiteral("Kad callback via buddy (file %1): not made: %2").arg(fileId, why));
            return;
        }
        auto done = std::make_shared<bool>(false);
        QPointer<KadNode> node(m_node.get());
        connect(cb, &PeerConnection::handshakeComplete, this, [this, done, node, fileId](PeerConnection *) {
            if (*done) return;
            *done = true;
            if (node) node->noteCallback(KadNode::CallbackEvent::Connected);
            emit logMessage(QStringLiteral("Kad callback via buddy (file %1): connected, the downloader can ask for it").arg(fileId));
        });
        connect(cb, &PeerConnection::closed, this, [this, done, node, fileId](PeerConnection *, const QString &reason) {
            if (*done) return;
            *done = true;
            if (node) node->noteCallback(KadNode::CallbackEvent::ConnectFailed);
            emit logMessage(QStringLiteral("Kad callback via buddy (file %1): connect failed: %2").arg(fileId, reason));
        });
        return;
    }
    case OP_BUDDYPING:
        if (pc == m_servedBuddyPc && m_clock.elapsed() >= m_servedPongAtMs) {
            pc->send(PROT_EMULE, OP_BUDDYPONG);
            m_servedPongAtMs = m_clock.elapsed() + s_buddyPongGapMs;
        }
        return;
    default:
        return;   // OP_BUDDYPONG, OP_REASKCALLBACKTCP
    }
}

} // namespace mx::ed2k::kad

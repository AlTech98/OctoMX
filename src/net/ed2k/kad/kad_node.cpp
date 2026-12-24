// SPDX-License-Identifier: GPL-3.0-or-later
// Parts of this file are adapted from eMule 0.50a (Copyright (C) the eMule team,
// https://www.emule-project.net; kademlia/net/PacketTracking.cpp, KademliaUDPListener.cpp), GPL-2.0-or-later;
// this file is distributed under GPL-3.0-or-later. See NOTICE.
#include "kad_node.h"
#include "kad_trace.h"
#include "mx/ui_text.h"

#include "../ed2k_opcodes.h"
#include "../ed2k_search.h"
#include "../ed2k_util.h"
#include "mx/log_text.h"

#include <QtCore/QDataStream>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QMap>
#include <QtCore/QRandomGenerator>
#include <QtCore/QSaveFile>
#include <algorithm>
#include <limits>

namespace mx::ed2k::kad {

static constexpr qint64 KADEMLIADISCONNECTDELAY = 20 * 60;
static constexpr int KADEMLIAFIREWALLCHECKS = 4;
static constexpr qint64 KADEMLIAREPUBLISHTIMEK = 24 * 3600;
static constexpr qint64 KADEMLIAREPUBLISHTIMES = 5 * 3600;
static constexpr qint64 KADEMLIAREASKTIME = 3600;
static constexpr int KADEMLIATOTALFILE = 5;
static constexpr int UDP_FIREWALLTEST_CLIENTSTOASK = 2;
static constexpr int EXTERNAL_PORT_ASKIPS = 3;

// [share-kad] publishing. eMule (opcodes.h, SharedFileList.cpp Publish): one keyword and one source store lookup may
// start every KADEMLIAPUBLISHTIME (2 s), at most KADEMLIATOTALSTOREKEY (2) and KADEMLIATOTALSTORESRC (3) at once,
// counting those that wait 15 s to be removed. A store lookup lasts d seconds (10 nodes answered or 120 s, then 15 s),
// so eMule stores at most 3 / d sources a second: with d = 40 s (25 s to the 10th answer, then 15 s) 1,350 files in the
// 5 hours a source entry lives, with d = 135 s 400. OctoMX keeps eMule's pace (one start each 2 s per kind, only for an
// entry that is due: what a node receives from us is what it receives from an eMule publishing at full pace) and lets
// more run at once, so that the pace, not the wait for slow nodes, is the limit: 20 source and 10 keyword lookups
// (only those still storing count). Table in docs/status/share-kad.md.
// eMule's 3 at once also keep its start rate low (about 4.5 a minute), and with it the KADEMLIA2_REQ each contact gets:
// every lookup opens with one to the ALPHA_QUERY contacts nearest its target, and may ask one of them twice (the "more"
// request). With hundreds of contacts that is about one a minute per contact; with a few (after a start, a sparse view)
// all go to the same nodes, and eMule and aMule take 10 a minute from one address and ban it above 50 (PacketTracking;
// seen with aMule 2.3.3). So a store lookup starts only while each of its first nodes, and the next ALPHA_QUERY behind
// them, can take 2 more with 3 left for our searches and node lookups; otherwise its turn waits 2 s.
static constexpr int kStoreReqPerNode = 2;          // KADEMLIA2_REQ one lookup may send to one node
static constexpr int kStoreReqHeadroom = 3;         // of the receiver's 10 a minute, kept for the other lookups
static constexpr int kPublishPaceSecs = 2;          // eMule KADEMLIAPUBLISHTIME
static constexpr int kStoreSrcAtOnce = 20;          // eMule 3
// [kad-616] r5 (the owner's decision of 25 Dec): while at least a quarter of the files have no entry that leads to us
// (a buddy came or changed: every entry names the old way; a start with a large library; a changed address), source
// store lookups start each second with up to 40 at once; back to one each 2 s and 20 at once when less than a tenth is
// due (the gap keeps it from flapping around 25 %; a tenth, not a fifth, so that the end of the round does not crawl at
// the old pace: 23 minutes for 1,200 files instead of 26).
// Also while kFastPaceDue or more are due, whatever the share: a round at the faster pace comes due again five hours
// later at the rate it was stored (about 57 a minute), more than the old pace clears (30), and an entry due 10 min before
// it ends (kRepublishLead) expired when more than 300 waited before it: without this rule 4,377 of 5,000 files were left
// at the sixth hour (largeLibraryKeptAlive). 150 is what the old pace clears in half that lead; it ends below kFastPaceEndDue.
// Every per-node limit stays as it is: a lookup starts only when its first nodes can take it (storeStartFits), each of
// its requests is sent only while the node can take it (lookupSendRequest), PUBLISH_SOURCE_REQ stays at 2 a minute per
// node, and the datagram budget (80 a second) is shared as before. Keyword lookups keep eMule's pace: a keyword entry
// names the file, not the way to reach us, so a buddy change does not void it
static constexpr int kFastPaceSecs = 1;
static constexpr int kStoreSrcAtOnceFast = 40;
static constexpr int kFastPaceDue = 150;
static constexpr int kFastPaceEndDue = 50;
static constexpr int kStoreKeyAtOnce = 10;          // eMule 2
static constexpr qint64 kRepublishLead = 600;       // an alive entry is stored again 10 min before it expires
static constexpr qint64 kRetryNoAnswer = 3600;      // a store no node answered: again after an hour (eMule: 5 h / 24 h)
static constexpr qint64 kKeywordFollowUp = 300;     // files of a keyword that did not fit: the next lookup 5 min later
static constexpr int kKeywordFilesAlive = 150;      // eMule: 150 files per keyword publish, then the list rotates
// [share-kad] a keyword's PUBLISH_KEY_REQ to one node: at most 3 (an eMule / aMule receiver drops the 4th of a minute
// from one IP and bans at 16, PacketTracking.cpp), at most 50 entries each (eMule, Search.cpp STOREKEYWORD), and each
// datagram at most 4,000 bytes packed (eMule receives into 5,000 bytes, ClientUDPSocket.cpp; obfuscation adds < 40)
static constexpr int kKeyPacketsPerNode = 3;
static constexpr int kKeyEntriesPerPacket = 50;
static constexpr int kMaxKadFrame = 4000;
// [share-kad] buddy search. eMule (Kademlia.cpp, ClientList.cpp): first after 5 min, then every 20 min, always around
// the same target (our ID inverted), each search up to 11 FINDBUDDY_REQ (SEARCHFINDBUDDY_TOTAL 10): 33 an hour to the
// same ~11 nodes. OctoMX: the first search as eMule; after a search without an offer every 10 min around another
// region of the ID space (a region where we know a node), never more than 66 requests in an hour, and one node asked
// at most once in 20 min (so a node gets fewer than from eMule). At once again when the buddy is lost (as eMule)
static constexpr qint64 kBuddySearchEvery = 600;
static constexpr int kBuddyRequestsPerHour = 66;
static constexpr int kBuddyRequestsPerSearch = 11;
static constexpr qint64 kBuddyAskSameNodeSecs = 1200;
static constexpr qint64 kBuddyOfferMaxAge = 120;    // the offering node expects us for 2 min (our side: kadIncomingBuddy)
static constexpr qint64 kBuddyConnectTimeout = 90;  // a buddy connect that the host never reports: failed

static bool isTrackedRequest(quint8 op)
{
    switch (op) {
    case KADEMLIA2_BOOTSTRAP_REQ: case KADEMLIA2_HELLO_REQ: case KADEMLIA2_HELLO_RES: case KADEMLIA2_REQ:
    case KADEMLIA2_SEARCH_NOTES_REQ: case KADEMLIA2_PUBLISH_KEY_REQ: case KADEMLIA2_PUBLISH_SOURCE_REQ:
    case KADEMLIA2_PUBLISH_NOTES_REQ: case KADEMLIA_FINDBUDDY_REQ: case KADEMLIA_CALLBACK_REQ: case KADEMLIA2_PING:
        return true;
    default:
        return false;
    }
}

KadNode::KadNode(KadHost *host, const KadConfig &cfg, QObject *parent)
    : QObject(parent), m_host(host), m_cfg(cfg), m_index(cfg.index)
{
    qRegisterMetaType<mx::ed2k::kad::KadSource>();
    qRegisterMetaType<QList<mx::ed2k::kad::KadSource>>();
    loadPrefs();
    loadPublishState();   // [share-kad]
}

KadNode::~KadNode()
{
    if (m_running) stop();
    qDeleteAll(m_lookups);
}

// ---------------------------------------------------------------- lifecycle
void KadNode::start()
{
    if (m_running) return;
    m_running = true;
    const qint64 now = m_host->kadNowSecs();
    m_startedAt = now;
    RoutingOptions ro;
    ro.allowLan = m_cfg.allowLan;
    ro.allowSameIp = m_cfg.allowSameIp;
    m_routing = std::make_unique<RoutingTable>(m_id, ro);
    m_usersCacheAge.invalidate();   // [iss-7] a new table: the estimate is computed again
    loadNodesFile();
    m_nextSelfLookup = now + (m_cfg.fastStart ? 5 : 180);
    m_nextFirewallCheck = now + 3600;
    m_nextFindBuddy = now + m_cfg.findBuddyDelaySecs;
    m_nextSave = now + 600;
    m_nextBootstrap = now;
    m_nextPublishKey = m_nextPublishSrc = now;
    m_recheckIp = 0;
    m_fwAcks = 0;
    m_lastFirewallState = true;
    m_udpFirewalled = m_udpLastState = m_udpTimedOut = false;
    m_udpVerified = !m_cfg.firewallChecks || m_cfg.forceUdpFirewalled;
    m_udpChecksRunning = m_udpChecksFinished = 0;
    m_udpLastVerdict = FirewallInfo::Udp::None;
    m_udpTestNeedsLookup = m_cfg.firewallChecks;
    m_udpTestStart = 0;   // [iss-17] the clock of the UDP test starts with its first lookup (as aMule: Connected())
    m_sparseEvery = 10;   // [kad-2]
    m_selfEvery = 60;
    m_sparseAddedMark = m_selfAddedMark = 0;
    m_sparseReset = m_sparseWasConnected = false;
    m_lookupsUnanswered = 0;
    m_tokens = m_cfg.maxPacketsPerSec;
    m_tokenMs = m_host->kadNowMs();
    m_buddySeries = 0;   // [share-kad]
    m_buddyRegions.clear();
    m_buddyOffers.clear();
    m_buddyConnectPending = false;
    m_nextSummary = now + 1800;
    m_summaryMark = m_ctr;
    m_lastGateOpen = true;
    // [share-kad] log privacy: the first 8 characters of an ID at most
    emit logMessage(QStringLiteral("started: KadID %1..., %2 contacts from nodes.dat").arg(m_id.toHex().left(8), QString::number(contacts())));
    // warm start: tell a few known contacts that we are back (refreshes them and us in their tables)
    if (m_cfg.warmStartHellos > 0) {
        QList<const Contact *> all = m_routing->all();
        std::stable_sort(all.begin(), all.end(), [](const Contact *a, const Contact *b) { return a->type < b->type; });
        int n = 0;
        for (const Contact *c : all) {
            if (n >= m_cfg.warmStartHellos) break;
            if (!c->ipVerified) continue;
            sendMyDetails(KADEMLIA2_HELLO_REQ, c->ip, c->udpPort, c->version, SenderKey{c->udpKey, c->udpKeyIp},
                          c->version >= KADEMLIA_VERSION6_49aBETA ? &c->id : nullptr, false);
            ++n;
        }
    }
    emit statusChanged();
}

void KadNode::stop()
{
    if (!m_running) return;
    saveNodesDat();
    savePrefs();
    savePublishState();   // [share-kad]
    m_running = false;
    m_storeJobs.clear();
    m_buddyOffers.clear();
    m_buddyConnectPending = false;
    for (auto it = m_queries.begin(); it != m_queries.end(); ++it)
        if (!it->done) { it->done = true; emit searchDone(it.key()); }
    m_queries.clear();
    m_pendingKeywordLookups.clear();
    traceStop();   // [maps-1]
    qDeleteAll(m_lookups);
    m_lookups.clear();
    m_searchAsked.clear();
    m_routing.reset();
    m_bootstrap.clear();
    m_outTrack.clear();
    m_inTrack.clear();
    m_buddyIp = 0;
    m_buddyPort = 0;
    m_buddyWasLost = false;   // [kad-616] a new session has not lost one
    m_fastPace = false;       // [kad-616] r5 decided again by the next publish turn
    m_lastContact = 0;
    emit statusChanged();
}

bool KadNode::connected() const
{
    if (!m_running || !m_lastContact || contacts() == 0) return false;
    return m_host->kadNowSecs() - m_lastContact < KADEMLIADISCONNECTDELAY;
}

bool KadNode::firewalled() const
{
    if (m_cfg.forceTcpFirewalled) return true;
    if (!m_cfg.firewallChecks) return false;
    if (m_fwAcks < 2) {
        if (m_recheckIp < KADEMLIAFIREWALLCHECKS) return m_lastFirewallState;
        return true;
    }
    return false;
}

bool KadNode::firewallKnown() const
{
    return m_cfg.forceTcpFirewalled || !m_cfg.firewallChecks || m_fwHadVerdict || m_fwAcks >= 2 || m_recheckIp >= KADEMLIAFIREWALLCHECKS;
}

// [diag-1]
KadNode::FirewallInfo KadNode::firewallInfo() const
{
    FirewallInfo f;
    f.checksOn = m_cfg.firewallChecks;
    f.tcpAcks = m_fwAcks;
    f.tcpAnswers = m_recheckIp;
    f.tcpNeeded = KADEMLIAFIREWALLCHECKS;
    f.tcpChecked = m_fwAcks >= 2 || m_recheckIp >= KADEMLIAFIREWALLCHECKS || m_fwHadVerdict;
    f.udpVerified = m_udpVerified;
    f.udpTimedOut = m_udpTimedOut;
    f.udpFinished = m_udpChecksFinished;
    f.udpNeeded = UDP_FIREWALLTEST_CLIENTSTOASK;
    using V = FirewallInfo::Udp;
    if (m_udpChecksFinished >= UDP_FIREWALLTEST_CLIENTSTOASK) f.udpVerdict = m_udpFirewalled ? V::Firewalled : V::Open;
    else if (m_udpTimedOut) f.udpVerdict = V::TimedOut;
    else if ((f.udpVerdict = m_udpLastVerdict) != V::None) f.udpVerdictIsOld = true;
    return f;
}

void KadNode::recheckFirewall()
{
    m_nextFirewallCheck = 0;
}

bool KadNode::udpFirewalled() const
{
    if (m_cfg.forceUdpFirewalled) return true;
    if (!m_cfg.firewallChecks) return false;
    const bool running = m_udpChecksFinished < UDP_FIREWALLTEST_CLIENTSTOASK;
    if (running && m_udpTimedOut) return true;
    if (running) return m_udpLastState;
    return m_udpFirewalled;
}

quint8 KadNode::connectOptions(bool withCallback) const
{
    quint8 o = m_host->kadCryptOptions() & 0x07;
    if (withCallback && directCallbackPossible()) o |= 0x08;
    return o;
}

quint32 KadNode::estimatedUsers() const
{
    if (!m_routing) return 0;
    if (m_cfg.allowLan && m_cfg.allowSameIp) return quint32(m_routing->count());   // LAN mode: count what we see
    // [iss-7] a coarse figure for the status line (eMule shows it rounded): the routing table changes
    // over tens of seconds (zone timers 60 s, contacts expire after minutes), so a value 10 s old says
    // the same; the first call computes it, a node without a routing table answers 0 above
    static constexpr qint64 kUsersCacheMs = 10000;
    if (!m_usersCacheAge.isValid() || m_usersCacheAge.elapsed() >= kUsersCacheMs) {
        m_usersCache = m_routing->estimateUsers();
        m_usersCacheAge.start();
    }
    return m_usersCache;
}

quint32 KadNode::ourEd2kIp() const
{
    if (m_kadIp) return kadIpToEd2k(m_kadIp);
    return m_host->kadPublicIp();
}

quint32 KadNode::keyValue(const SenderKey &sk) const
{
    return sk.ip == ourEd2kIp() ? sk.key : 0;
}

// [iss-11] estimates: a contact ~250 bytes, a running lookup with its candidates ~16 KB, an entry other
// nodes stored here ~400 bytes (the index has its own limits), a file or keyword we publish ~300 bytes
QList<mx::MemoryUse> KadNode::memoryUse() const
{
    const qint64 stored = qint64(m_index.keywordEntries()) + m_index.sourceEntries();
    qint64 pubFiles = 0;
    for (const PubKeyword &k : m_keywords) pubFiles += k.files.size();
    qint64 kwFiles = 0;   // [share-kad] the publish state: ~80 bytes a source, ~40 a keyword's file
    for (const KwPub &k : m_kwPub) kwFiles += k.fileStoredAt.size();
    return {{QStringLiteral("Kad contacts"), qint64(contacts()), qint64(contacts()) * 250},
            {QStringLiteral("Kad lookups"), qint64(m_lookups.size()), qint64(m_lookups.size()) * 16 * 1024},
            {QStringLiteral("Kad entries stored for others"), stored, stored * 400},
            {QStringLiteral("Kad published"), qint64(m_shared.size()) + m_keywords.size(),
             (qint64(m_shared.size()) + pubFiles) * 300 + qint64(m_srcPub.size()) * 80 + kwFiles * 40}};
}

// [iss-11] the keywords of the shared files that a node stored, of publishedKeywordCount()
// [share-kad] a keyword counts while one of its files is stored under it and alive
int KadNode::storedKeywordCount() const
{
    int n = 0;
    const qint64 now = m_host->kadNowSecs();
    for (auto it = m_keywords.cbegin(); it != m_keywords.cend(); ++it) {
        auto k = m_kwPub.constFind(it.key());
        if (k == m_kwPub.cend()) continue;
        for (const QByteArray &f : it->files)
            if (kwFileAlive(*k, f, now)) { ++n; break; }
    }
    return n;
}

int KadNode::runningStoreLookups(bool keywords) const
{
    int n = 0;
    const LookupType t = keywords ? LookupType::StoreKeyword : LookupType::StoreFile;
    for (const Lookup *l : std::as_const(m_lookups))
        if (l->type() == t && !l->stopping()) ++n;
    return n;
}

// [iss-11] the lookups running now, by kind ("publish-source 3, find-buddy 1"), for the Connection Test
QString KadNode::lookupSummary() const
{
    QMap<QString, int> n;
    for (const Lookup *l : std::as_const(m_lookups)) ++n[lookupTypeName(l->type())];
    QStringList parts;
    for (auto it = n.cbegin(); it != n.cend(); ++it) parts << QStringLiteral("%1 %2").arg(it.key(), QString::number(it.value()));
    return parts.join(QStringLiteral(", "));   // [lang-1] empty: none (the caller says so in its own sentence)
}

int KadNode::publishedFileCount() const
{
    if (!m_running) return 0;
    int n = 0;
    const qint64 now = m_host->kadNowSecs();
    for (auto it = m_shared.cbegin(); it != m_shared.cend(); ++it) {
        auto s = m_srcPub.constFind(it.key());
        if (s != m_srcPub.cend() && srcAlive(*s, now)) ++n;   // [iss-11] M2: expired ones do not count; [share-kad] nor stale ones
    }
    return n;
}

bool KadNode::filePublished(const QByteArray &ed2kHash) const
{
    if (!m_running || !m_shared.contains(ed2kHash)) return false;
    auto s = m_srcPub.constFind(ed2kHash);
    return s != m_srcPub.cend() && srcAlive(*s, m_host->kadNowSecs());
}

// ---------------------------------------------------------------- [share-kad] publish state
KadNode::Reach KadNode::currentReach() const
{
    using V = KadPublishState::Via;
    Reach r;
    if (!firewalled()) {
        r.via = quint8(V::Open);
        r.ip = ourEd2kIp();
        r.port = m_host->kadTcpPort();
    } else if (directCallbackPossible()) {
        r.via = quint8(V::DirectCallback);
        r.ip = ourEd2kIp();
        r.port = m_host->kadTcpPort();
    } else if (hasBuddy()) {
        r.via = quint8(V::Buddy);
        r.ip = m_buddyIp;
        r.port = m_buddyPort;
    }
    return r;
}

// a source entry is alive while it lives (5 h) and still says how to reach us: an open entry names our address as the
// storing node saw it (and our TCP port), a buddy entry the buddy's. Our address unknown (0) on either side: taken as the same
bool KadNode::srcAlive(const SrcPub &s, qint64 now) const
{
    if (!s.storedAt || now - s.storedAt >= KADEMLIAREPUBLISHTIMES || s.storedAt > now + 600) return false;
    const Reach c = currentReach();
    if (!c.via || c.via != s.reach.via || c.port != s.reach.port) return false;
    return !c.ip || !s.reach.ip || c.ip == s.reach.ip;
}

bool KadNode::kwFileAlive(const KwPub &k, const QByteArray &file, qint64 now) const
{
    const qint64 t = k.fileStoredAt.value(file);
    return t && now - t < KADEMLIAREPUBLISHTIMEK && t <= now + 600;
}

// the files of a keyword to store now: those not alive, then those that expire within kRepublishLead, the longest
// waiting first, while fewer than kKeywordFilesAlive of its files are alive (eMule's 150, so one publisher's share of a
// word stays what eMule's is: the receiving node rates a word with many entries from one address as spam)
QList<QByteArray> KadNode::kwDueFiles(const KadId &target, qint64 now, int max) const
{
    const auto pk = m_keywords.constFind(target);
    if (pk == m_keywords.cend()) return {};
    const KwPub k = m_kwPub.value(target);
    int keep = 0;
    QList<QPair<qint64, QByteArray>> due;
    for (const QByteArray &f : pk->files) {
        if (!m_shared.contains(f)) continue;
        const qint64 t = k.fileStoredAt.value(f);
        if (kwFileAlive(k, f, now) && now < t + KADEMLIAREPUBLISHTIMEK - kRepublishLead) ++keep;
        else due.append({kwFileAlive(k, f, now) ? t : 0, f});
    }
    std::sort(due.begin(), due.end());
    QList<QByteArray> out;
    const int room = qMin(max, kKeywordFilesAlive - keep);
    for (int i = 0; i < due.size() && i < room; ++i) out.append(due[i].second);
    return out;
}

KadPublishState KadNode::publishState(const mx::SharedFile &f, bool keywords) const
{
    using R = KadPublishState::Reason;
    KadPublishState st;
    if (f.hashes.ed2k.size() != 16 || f.size <= 0 || f.name.isEmpty()) { st.reason = R::NoHashOrName; return st; }
    const QByteArray h = f.hashes.ed2k;
    const qint64 now = m_host->kadNowSecs();
    const auto s = m_srcPub.constFind(h);
    const bool alive = m_running && s != m_srcPub.cend() && srcAlive(*s, now);
    if (s != m_srcPub.cend() && s->storedAt) {
        st.storedAt = s->storedAt;
        st.nodes = s->nodes;
        st.via = KadPublishState::Via(s->reach.via);
        st.expiresAt = s->storedAt + KADEMLIAREPUBLISHTIMES;
    }
    if (s != m_srcPub.cend()) st.dueAt = alive ? s->next : (s->retryAt > now ? s->retryAt : 0);
    for (const QString &w : keywords ? kadGetWords(f.name) : QStringList()) {
        ++st.keywords;
        const auto k = m_kwPub.constFind(kadKeywordHash(w));
        if (k == m_kwPub.cend() || !kwFileAlive(*k, h, now)) continue;
        ++st.keywordsAlive;
        const qint64 t = k->fileStoredAt.value(h);
        if (!st.keywordsStoredAt || t < st.keywordsStoredAt) st.keywordsStoredAt = t;
        if (!st.keywordsExpireAt || t + KADEMLIAREPUBLISHTIMEK < st.keywordsExpireAt) st.keywordsExpireAt = t + KADEMLIAREPUBLISHTIMEK;
    }
    st.published = alive && m_shared.contains(h);
    if (!m_shared.contains(h)) st.reason = R::NotShared;
    else if (st.published) st.reason = R::None;
    else if (!m_cfg.publish) st.reason = R::PublishingOff;
    else if (!m_running || !connected()) st.reason = R::NotConnected;
    else if (!m_publishAllowed) st.reason = R::SelfLookupPending;
    else if (publishWaitsForBuddy()) st.reason = m_buddyWasLost ? R::BuddyLost : R::FirewalledNoBuddy;
    else if (m_lookups.contains(KadId::fromHash(h)) && m_lookups.value(KadId::fromHash(h))->type() == LookupType::StoreFile) st.reason = R::Publishing;
    else st.reason = R::WaitingForTurn;
    return st;
}

QString KadNode::statusText() const
{
    return statusTyped().english();
}

mx::TypedText KadNode::statusTyped() const
{
    if (!m_running) return MX_TT("Offline");
    if (!connected()) {
        if (contacts() > 0) return MX_TT("Bootstrapping... (%1)").arg(mx::typedNoun(contacts(), MX_TR("contact")));
        return MX_TT("Bootstrapping...");
    }
    mx::TypedText fw;
    if (!firewalled()) fw = MX_TT("open");
    else if (hasBuddy()) fw = MX_TT("firewalled, buddy");
    else if (directCallbackPossible()) fw = MX_TT("firewalled, UDP open");
    else fw = MX_TT("firewalled");
    return MX_TT("Connected: %1, %2").arg(mx::typedNoun(contacts(), MX_TR("contact"))).arg(fw);
}

// ---------------------------------------------------------------- persistence
void KadNode::loadPrefs()
{
    bool haveId = false;
    if (!m_cfg.dataDir.isEmpty()) {
        QFile f(QDir(m_cfg.dataDir).filePath(QStringLiteral("preferencesKad.dat")));
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray d = f.read(64);
            Reader r(d);
            const quint32 ip = r.u32();
            r.u16();
            const QByteArray id = r.bytes(16);
            if (r.ok()) {
                m_id = KadId::fromWire(id);
                haveId = !m_id.isZero();
                m_kadIp = 0;
                Q_UNUSED(ip)
            }
        }
        QFile j(QDir(m_cfg.dataDir).filePath(QStringLiteral("kad.json")));
        if (j.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(j.read(65536)).object();
            m_udpKey = quint32(o.value(QStringLiteral("udpKey")).toDouble());
        }
    }
    if (!haveId) m_id = KadId::random();
    while (m_udpKey == 0) m_udpKey = QRandomGenerator::system()->generate();
    savePrefs();
}

void KadNode::savePrefs() const
{
    if (m_cfg.dataDir.isEmpty()) return;
    QDir().mkpath(m_cfg.dataDir);
    {
        QSaveFile f(QDir(m_cfg.dataDir).filePath(QStringLiteral("preferencesKad.dat")));
        if (f.open(QIODevice::WriteOnly)) {
            Writer w(23);
            w.u32(m_kadIp).u16(0).bytes(m_id.toWire()).u8(0);
            f.write(w.data());
            f.commit();
        }
    }
    QSaveFile j(QDir(m_cfg.dataDir).filePath(QStringLiteral("kad.json")));
    if (j.open(QIODevice::WriteOnly)) {
        QJsonObject o;
        o.insert(QStringLiteral("udpKey"), double(m_udpKey));
        o.insert(QStringLiteral("kadId"), m_id.toHex());
        j.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
        j.commit();
    }
}

// [share-kad] kadpublish.dat: what nodes stored, so that a start does not begin from scratch. eMule keeps the next
// source publish time per file in known.met (FT_KADLASTPUBLISHSRC) and nothing of the keywords. Big-endian, versioned:
//   "MXKP" u32 version=1
//   u32 n; n × { hash[16] i64 storedAt u16 nodes u8 via u32 ip u16 port i64 lastTry i64 next i64 retryAt }
//   u32 k; k × { u32 target[4] i64 lastTry i64 next u16 nodes u32 m; m × { hash[16] i64 storedAt } }
// Only what can still matter is written: entries stored or tried in the last 24 h.
static constexpr quint32 kPubMagic = 0x4D584B50, kPubVersion = 1;

bool KadNode::savePublishState()
{
    if (m_cfg.dataDir.isEmpty()) return false;
    const qint64 now = m_host->kadNowSecs();
    // what can no longer matter goes: files no longer shared and keywords no longer ours, nothing alive or tried in 24 h
    for (auto it = m_srcPub.begin(); it != m_srcPub.end();) {
        if (!m_shared.contains(it.key()) && now - qMax(it->storedAt, it->lastTry) >= KADEMLIAREPUBLISHTIMEK) it = m_srcPub.erase(it);
        else ++it;
    }
    for (auto it = m_kwPub.begin(); it != m_kwPub.end();) {
        for (auto f = it->fileStoredAt.begin(); f != it->fileStoredAt.end();) {
            if (now - f.value() >= KADEMLIAREPUBLISHTIMEK) f = it->fileStoredAt.erase(f); else ++f;
        }
        if (!m_keywords.contains(it.key()) && it->fileStoredAt.isEmpty() && now - it->lastTry >= KADEMLIAREPUBLISHTIMEK) it = m_kwPub.erase(it);
        else ++it;
    }
    QByteArray out;
    {
        QDataStream ds(&out, QIODevice::WriteOnly);
        ds.setVersion(QDataStream::Qt_5_15);
        ds << kPubMagic << kPubVersion;
        QList<QByteArray> keys;
        for (auto it = m_srcPub.cbegin(); it != m_srcPub.cend(); ++it)
            if (now - qMax(it->storedAt, it->lastTry) < KADEMLIAREPUBLISHTIMEK) keys << it.key();
        ds << quint32(keys.size());
        for (const QByteArray &h : std::as_const(keys)) {
            const SrcPub &s = m_srcPub[h];
            ds.writeRawData(h.constData(), 16);
            ds << qint64(s.storedAt) << quint16(s.nodes) << quint8(s.reach.via) << quint32(s.reach.ip) << quint16(s.reach.port)
               << qint64(s.lastTry) << qint64(s.next) << qint64(s.retryAt);
        }
        QList<KadId> kws;
        for (auto it = m_kwPub.cbegin(); it != m_kwPub.cend(); ++it)
            if (!it->fileStoredAt.isEmpty() || now - it->lastTry < KADEMLIAREPUBLISHTIMEK) kws << it.key();
        ds << quint32(kws.size());
        for (const KadId &t : std::as_const(kws)) {
            const KwPub &k = m_kwPub[t];
            ds << t.chunk(0) << t.chunk(1) << t.chunk(2) << t.chunk(3) << qint64(k.lastTry) << qint64(k.next) << quint16(k.nodes);
            QList<QPair<QByteArray, qint64>> files;
            for (auto f = k.fileStoredAt.cbegin(); f != k.fileStoredAt.cend(); ++f)
                if (now - f.value() < KADEMLIAREPUBLISHTIMEK && f.key().size() == 16) files.append({f.key(), f.value()});
            ds << quint32(files.size());
            for (const auto &f : std::as_const(files)) {
                ds.writeRawData(f.first.constData(), 16);
                ds << qint64(f.second);
            }
        }
    }
    QDir().mkpath(m_cfg.dataDir);
    QSaveFile f(QDir(m_cfg.dataDir).filePath(QStringLiteral("kadpublish.dat")));
    if (!f.open(QIODevice::WriteOnly) || f.write(out) != out.size() || !f.commit()) return false;
    m_pubDirty = false;
    return true;
}

void KadNode::loadPublishState()
{
    if (m_cfg.dataDir.isEmpty()) return;
    QFile f(QDir(m_cfg.dataDir).filePath(QStringLiteral("kadpublish.dat")));
    if (!f.open(QIODevice::ReadOnly) || f.size() > 64 * 1024 * 1024) return;
    QDataStream ds(&f);
    ds.setVersion(QDataStream::Qt_5_15);
    quint32 magic = 0, version = 0, n = 0;
    ds >> magic >> version;
    if (magic != kPubMagic || version != kPubVersion) return;
    const qint64 now = m_host->kadNowSecs();
    // a time in the future (the clock went back): not trusted
    auto sane = [now](qint64 t) { return (t > 0 && t <= now + 600) ? t : qint64(0); };
    QHash<QByteArray, SrcPub> src;
    QHash<KadId, KwPub> kw;
    ds >> n;
    for (quint32 i = 0; i < n && ds.status() == QDataStream::Ok && i < 1000000; ++i) {
        QByteArray h(16, '\0');
        if (ds.readRawData(h.data(), 16) != 16) break;
        SrcPub s;
        qint64 storedAt = 0, lastTry = 0, next = 0, retryAt = 0;
        quint16 nodes = 0, port = 0;
        quint8 via = 0;
        quint32 ip = 0;
        ds >> storedAt >> nodes >> via >> ip >> port >> lastTry >> next >> retryAt;
        s.storedAt = sane(storedAt);
        s.nodes = nodes;
        s.reach.via = via <= quint8(KadPublishState::Via::Buddy) ? via : 0;
        s.reach.ip = ip;
        s.reach.port = port;
        s.lastTry = sane(lastTry);
        s.next = s.storedAt ? qMin(next, s.storedAt + KADEMLIAREPUBLISHTIMES) : 0;
        s.retryAt = qMin(retryAt, now + kRetryNoAnswer);
        if (ds.status() == QDataStream::Ok) src.insert(h, s);
    }
    ds >> n;
    for (quint32 i = 0; i < n && ds.status() == QDataStream::Ok && i < 1000000; ++i) {
        quint32 c0 = 0, c1 = 0, c2 = 0, c3 = 0, m = 0;
        KwPub k;
        qint64 lastTry = 0, next = 0;
        quint16 nodes = 0;
        ds >> c0 >> c1 >> c2 >> c3 >> lastTry >> next >> nodes >> m;
        k.lastTry = sane(lastTry);
        k.next = qMin(next, now + KADEMLIAREPUBLISHTIMEK);
        k.nodes = nodes;
        for (quint32 j = 0; j < m && ds.status() == QDataStream::Ok && j < 100000; ++j) {
            QByteArray h(16, '\0');
            if (ds.readRawData(h.data(), 16) != 16) break;
            qint64 t = 0;
            ds >> t;
            if (sane(t)) k.fileStoredAt.insert(h, t);
        }
        if (ds.status() == QDataStream::Ok) kw.insert(KadId(c0, c1, c2, c3), k);
    }
    if (ds.status() != QDataStream::Ok) return;   // a damaged file: start from nothing, as before
    m_srcPub = src;
    m_kwPub = kw;
}

void KadNode::loadNodesFile()
{
    if (m_cfg.dataDir.isEmpty()) return;
    QFile f(QDir(m_cfg.dataDir).filePath(QStringLiteral("nodes.dat")));
    if (!f.open(QIODevice::ReadOnly) || f.size() > 4 * 1024 * 1024) return;
    loadNodesDat(f.readAll(), QStringLiteral("nodes.dat"));
}

int KadNode::loadNodesDat(const QByteArray &data, const QString &origin)
{
    NodesDat nd;
    if (!parseNodesDat(data, &nd)) {
        emit logMessage(QStringLiteral("%1 is not a valid nodes.dat (%2 bytes)").arg(userText(origin), QString::number(data.size())));
        return 0;
    }
    const qint64 now = m_host->kadNowSecs();
    int n = 0;
    if (nd.bootstrapOnly || !m_routing) {
        // bootstrap edition: the 50 contacts closest to us become the bootstrap list
        std::multimap<KadId, BootNode> best;
        for (const NodesDatEntry &e : nd.entries) {
            if (e.peer.version <= 1 || !isGoodKadIpPort(e.peer.ip, e.peer.udpPort, m_cfg.allowLan)) continue;
            best.emplace(e.peer.id ^ m_id, BootNode{e.peer.ip, e.peer.udpPort, e.peer.id, e.peer.version});
            if (best.size() > 50) best.erase(std::prev(best.end()));
        }
        for (const auto &kv : best) { m_bootstrap.append(kv.second); ++n; }
        emit logMessage(QStringLiteral("%1 (bootstrap edition): %2 bootstrap contacts").arg(userText(origin), QString::number(n)));
        return n;
    }
    bool anyVerified = false;
    for (const NodesDatEntry &e : nd.entries) {
        if (nd.version == 0 && e.type >= 4) continue;
        KadPeer p = e.peer;
        if (nd.version == 0) p.version = 2;   // v0 files carry no version: assume Kad2
        bool verified = e.verified;
        if (m_routing->add(p, e.udpKey, e.udpKeyIp, verified, false, false, now, ourEd2kIp())) ++n;
        if (e.verified) anyVerified = true;
    }
    if (!anyVerified) m_routing->setAllVerified();   // old files: trust them once to bootstrap faster
    emit logMessage(QStringLiteral("%1 (v%2): %3 of %4 contacts added").arg(userText(origin), QString::number(nd.version), QString::number(n), QString::number(nd.entries.size())));
    emit statusChanged();
    return n;
}

QByteArray KadNode::nodesDatSnapshot() const
{
    QList<const Contact *> list = m_routing ? m_routing->all() : QList<const Contact *>();
    std::stable_sort(list.begin(), list.end(), [](const Contact *a, const Contact *b) {
        if (a->ipVerified != b->ipVerified) return a->ipVerified;
        return a->type < b->type;
    });
    QList<NodesDatEntry> entries;
    for (const Contact *c : list) {
        if (c->type >= 4) continue;
        NodesDatEntry e;
        e.peer = c->peer();
        e.udpKey = c->udpKey;
        e.udpKeyIp = c->udpKeyIp;
        e.verified = c->ipVerified;
        entries.append(e);
        if (entries.size() >= 1000) break;
    }
    return writeNodesDat(entries);
}

bool KadNode::saveNodesDat() const
{
    if (m_cfg.dataDir.isEmpty() || !m_routing || m_routing->count() == 0) return false;
    QDir().mkpath(m_cfg.dataDir);
    QSaveFile f(QDir(m_cfg.dataDir).filePath(QStringLiteral("nodes.dat")));
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(nodesDatSnapshot());
    return f.commit();
}

// ---------------------------------------------------------------- bootstrap
void KadNode::addBootstrapNode(quint32 hostIp, quint16 port, bool sendNow)
{
    if (!isGoodKadIpPort(hostIp, port, m_cfg.allowLan)) return;
    for (const BootNode &b : std::as_const(m_bootstrap)) if (b.ip == hostIp && b.port == port) return;
    if (m_bootstrap.size() < 200) m_bootstrap.prepend(BootNode{hostIp, port, KadId(), 0});
    if (sendNow && m_running) {
        m_bootstrap.removeFirst();
        sendKad(hostIp, port, KADEMLIA2_BOOTSTRAP_REQ, QByteArray(), nullptr, 0, true);
    }
}

void KadNode::bootstrapFromPeer(quint32 ed2kIp, quint16 kadPort, quint8 kadVersion)
{
    if (!m_running || connected() || kadVersion <= 1 || !kadPort) return;
    const qint64 now = m_host->kadNowSecs();
    if (now - m_lastPeerBootstrap < 10) return;
    m_lastPeerBootstrap = now;
    const quint32 ip = kadIpFromEd2k(ed2kIp);
    if (!isGoodKadIpPort(ip, kadPort, m_cfg.allowLan)) return;
    sendKad(ip, kadPort, KADEMLIA2_BOOTSTRAP_REQ, QByteArray(), nullptr, 0, true);
}

// ---------------------------------------------------------------- sending
bool KadNode::takeToken()
{
    const qint64 ms = m_host->kadNowMs();
    const double rate = qMax(1, m_cfg.maxPacketsPerSec);
    m_tokens = qMin(rate * 2, m_tokens + double(ms - m_tokenMs) * rate / 1000.0);
    m_tokenMs = ms;
    if (m_tokens < 1.0) return false;
    m_tokens -= 1.0;
    return true;
}

bool KadNode::sendKad(quint32 hostIp, quint16 port, quint8 opcode, const QByteArray &payload, const KadId *targetId,
                      quint32 receiverKey, bool request)
{
    if (!m_running || !port || !hostIp) return false;
    if (!takeToken()) { ++m_ctr.droppedRate; return false; }
    Q_UNUSED(request)
    const quint32 ed2kIp = kadIpToEd2k(hostIp);
    QByteArray wire = kadFrame(opcode, payload);
    const bool useId = targetId && !targetId->isZero();
    if (useId || receiverKey) {
        const QByteArray obf = obfuscateKad(wire, useId ? targetId : nullptr, receiverKey, verifyKeyFor(ed2kIp));
        if (!obf.isEmpty()) { wire = obf; ++m_ctr.obfuscatedOut; }
    }
    if (isTrackedRequest(opcode)) trackOut(hostIp, opcode);
    if (opcode == KADEMLIA2_PUBLISH_KEY_REQ || opcode == KADEMLIA2_PUBLISH_SOURCE_REQ || opcode == KADEMLIA_FINDBUDDY_REQ
        || opcode == KADEMLIA2_REQ) {
        QList<qint64> &sent = m_floodOut[(quint64(hostIp) << 8) | opcode];   // [share-kad] outAllowed()
        const qint64 ms = m_host->kadNowMs();
        while (!sent.isEmpty() && ms - sent.first() > 61000) sent.removeFirst();
        sent.append(ms);
    }
    if (m_contactedIps.size() < 100000) m_contactedIps.insert(hostIp);
    ++m_ctr.packetsOut;
    m_ctr.bytesOut += quint64(wire.size());
    m_host->kadSendDatagram(ed2kIp, port, wire);
    return true;
}

bool KadNode::sendToPeer(const KadPeer &p, quint8 opcode, const QByteArray &payload, bool request)
{
    quint32 rk = 0;
    if (const Contact *c = m_routing ? m_routing->find(p.id) : nullptr) rk = c->keyFor(ourEd2kIp());
    if (p.version >= KADEMLIA_VERSION6_49aBETA) return sendKad(p.ip, p.udpPort, opcode, payload, &p.id, rk, request);
    return sendKad(p.ip, p.udpPort, opcode, payload, nullptr, 0, request);
}

void KadNode::sendMyDetails(quint8 opcode, quint32 ip, quint16 port, quint8 version, const SenderKey &sk, const KadId *targetId,
                            bool requestAck)
{
    if (version <= 1) return;
    HelloMsg h;
    h.id = m_id;
    h.tcpPort = m_host->kadTcpPort();
    h.version = KADEMLIA_VERSION;
    const bool tcpFw = firewalled(), udpFw = udpFirewalled();
    if (version >= KADEMLIA_VERSION8_49b && (requestAck || tcpFw || udpFw)) {
        h.hasMisc = true;
        h.misc = quint8((requestAck ? 4 : 0) | (tcpFw ? 2 : 0) | (udpFw ? 1 : 0));
    }
    const QByteArray payload = encodeHello(h);
    if (version >= KADEMLIA_VERSION6_49aBETA)
        sendKad(ip, port, opcode, payload, (targetId && !targetId->isZero()) ? targetId : nullptr, keyValue(sk), opcode == KADEMLIA2_HELLO_REQ);
    else
        sendKad(ip, port, opcode, payload, nullptr, 0, opcode == KADEMLIA2_HELLO_REQ);
}

void KadNode::firewalledCheck(quint32 ip, quint16 port, const SenderKey &sk, quint8 version)
{
    if (!m_cfg.firewallChecks || m_cfg.forceTcpFirewalled || m_recheckIp >= KADEMLIAFIREWALLCHECKS) return;
    if (m_fwAsked.contains(ip) || m_fwAsked.size() >= 3 * KADEMLIAFIREWALLCHECKS) return;
    m_fwAsked.insert(ip, m_host->kadNowMs());
    if (version > KADEMLIA_VERSION6_49aBETA) {
        Firewalled2Req r;
        r.tcpPort = m_host->kadTcpPort();
        r.userHash = KadId::fromHash(m_host->kadUserHash());
        r.connectOptions = connectOptions(false);
        sendKad(ip, port, KADEMLIA_FIREWALLED2_REQ, encodeFirewalled2Req(r), nullptr, keyValue(sk), true);
    } else {
        Writer w; w.u16(m_host->kadTcpPort());
        sendKad(ip, port, KADEMLIA_FIREWALLED_REQ, w.data(), nullptr, keyValue(sk), true);
    }
}

// ---------------------------------------------------------------- tracking
void KadNode::trackOut(quint32 ip, quint8 opcode)
{
    QList<qint64> &l = m_outTrack[(quint64(ip) << 8) | opcode];
    l.append(m_host->kadNowMs());
    if (l.size() > 64) l.removeFirst();
}

bool KadNode::onOutTrackList(quint32 ip, quint8 opcode, bool remove)
{
    auto it = m_outTrack.find((quint64(ip) << 8) | opcode);
    if (it == m_outTrack.end()) return false;
    const qint64 now = m_host->kadNowMs();
    while (!it->isEmpty() && now - it->first() > 180000) it->removeFirst();
    if (it->isEmpty()) { m_outTrack.erase(it); return false; }
    if (remove) {
        it->removeFirst();
        if (it->isEmpty()) m_outTrack.erase(it);
    }
    return true;
}

// [share-kad] the receiver's side is inFloodAllowed() below (eMule's and aMule's rule): a counter that falls by one every
// 60 / limit seconds, the packet dropped above the limit. Counting our own sends of the last 61 s against the same limit
// never exceeds it (whatever falls out of our window has fallen out of theirs). In LAN mode a LAN address is not limited
// there, nor here.
bool KadNode::outAllowed(quint32 ip, quint8 opcode, int count) const
{
    int perMinute = 0;
    switch (opcode) {
    case KADEMLIA2_PUBLISH_KEY_REQ: perMinute = 3; break;
    case KADEMLIA2_PUBLISH_SOURCE_REQ: case KADEMLIA_FINDBUDDY_REQ: perMinute = 2; break;
    case KADEMLIA2_REQ: perMinute = 10; break;
    default: return true;
    }
    if (m_cfg.allowLan && isLanIp(ip)) return true;
    int recent = 0;
    const auto it = m_floodOut.constFind((quint64(ip) << 8) | opcode);
    if (it != m_floodOut.cend()) {
        const qint64 ms = m_host->kadNowMs();
        for (qint64 t : *it) if (ms - t <= 61000) ++recent;
    }
    return recent + count <= perMinute;
}

bool KadNode::inFloodAllowed(quint32 ip, quint8 opcode)
{
    int perMinute = 0;
    switch (opcode) {
    case KADEMLIA2_BOOTSTRAP_REQ: perMinute = 2; break;
    case KADEMLIA2_HELLO_REQ: perMinute = 3; break;
    case KADEMLIA2_REQ: perMinute = 10; break;
    case KADEMLIA2_SEARCH_NOTES_REQ: case KADEMLIA2_SEARCH_KEY_REQ: case KADEMLIA2_SEARCH_SOURCE_REQ:
    case KADEMLIA2_PUBLISH_KEY_REQ: perMinute = 3; break;
    case KADEMLIA2_PUBLISH_SOURCE_REQ: case KADEMLIA2_PUBLISH_NOTES_REQ: perMinute = 2; break;
    case KADEMLIA_FIREWALLED2_REQ: opcode = KADEMLIA_FIREWALLED_REQ; perMinute = 2; break;
    case KADEMLIA_FIREWALLED_REQ: perMinute = 2; break;
    case KADEMLIA_FINDBUDDY_REQ: perMinute = 2; break;
    case KADEMLIA_CALLBACK_REQ: perMinute = 1; break;
    case KADEMLIA2_PING: perMinute = 2; break;
    default: return true;   // responses are checked against the out track list
    }
    if (m_cfg.allowLan && isLanIp(ip)) return true;   // no flood detection in LAN mode (as eMule)
    const qint64 now = m_host->kadNowMs();
    const qint64 per = 60000 / perMinute;
    if (m_inTrack.size() > 50000) m_inTrack.clear();   // spoofed-address floods: bounded memory
    if (m_banned.size() > 20000) m_banned.clear();
    InTrack &t = m_inTrack[(quint64(ip) << 8) | opcode];
    if (t.count > 0 && now - t.firstMs > per) {
        const qint64 rm = (now - t.firstMs) / per;
        if (rm > t.count) { t.count = 0; t.firstMs = now; }
        else { t.count -= int(rm); t.firstMs += per * rm; }
    }
    if (t.count == 0) t.firstMs = now;
    ++t.count;
    if (t.count > perMinute * 5) {
        m_banned.insert(ip, now + 3600 * 1000);
        emit logMessage(QStringLiteral("banned %1 for an hour (flooding opcode 0x%2)").arg(userText(kadIpToString(ip)), QStringLiteral("%1").arg(opcode, 2, 16, QLatin1Char('0'))));
        return false;
    }
    return t.count <= perMinute;
}

// ---------------------------------------------------------------- receiving
Deobfuscated KadNode::deobfuscate(quint32 ed2kIp, const QByteArray &raw) const
{
    return kad::deobfuscate(raw, m_running ? &m_id : nullptr, m_host->kadUserHash(), ed2kIp, verifyKeyFor(ed2kIp));
}

void KadNode::handleDatagram(quint32 ed2kIp, quint16 port, const QByteArray &plain, bool obfuscated, bool validReceiverKey,
                             quint32 senderVerifyKey)
{
    if (!m_running) return;
    const quint32 ip = kadIpFromEd2k(ed2kIp);
    const qint64 nowMs = m_host->kadNowMs();
    auto ban = m_banned.constFind(ip);
    if (ban != m_banned.cend() && ban.value() > nowMs) return;
    if (port == 53 && senderVerifyKey == 0) return;   // no unencrypted packets from the DNS port
    quint8 op = 0;
    QByteArray payload;
    if (!kadUnframe(plain, &op, &payload)) { ++m_ctr.droppedMalformed; return; }
    ++m_ctr.packetsIn;
    m_ctr.bytesIn += quint64(plain.size());
    if (obfuscated) ++m_ctr.obfuscatedIn; else ++m_ctr.plainIn;
    const bool hadContact = connected();
    m_lastContact = m_host->kadNowSecs();
    if (!inFloodAllowed(ip, op)) {
        ++m_ctr.droppedFlood;
        if (op == KADEMLIA2_PUBLISH_KEY_REQ || op == KADEMLIA2_PUBLISH_SOURCE_REQ) ++m_ctr.droppedFloodPublish;   // [share-kad]
        return;
    }
    Ctx c{ip, port, obfuscated, validReceiverKey, SenderKey{senderVerifyKey, ourEd2kIp()}};
    process(c, op, payload);
    if (!hadContact && connected()) {
        emit logMessage(QStringLiteral("connected (%1 contacts)").arg(contacts()));
        emit statusChanged();
    }
}

void KadNode::process(const Ctx &c, quint8 op, const QByteArray &p)
{
    switch (op) {
    case KADEMLIA2_BOOTSTRAP_REQ: onBootstrapReq(c); break;
    case KADEMLIA2_BOOTSTRAP_RES: onBootstrapRes(c, p); break;
    case KADEMLIA2_HELLO_REQ: onHelloReq(c, p); break;
    case KADEMLIA2_HELLO_RES: onHelloRes(c, p); break;
    case KADEMLIA2_HELLO_RES_ACK: onHelloResAck(c, p); break;
    case KADEMLIA2_REQ: onReq(c, p); break;
    case KADEMLIA2_RES: onRes(c, p); break;
    case KADEMLIA2_SEARCH_KEY_REQ: onSearchKeyReq(c, p); break;
    case KADEMLIA2_SEARCH_SOURCE_REQ: onSearchSourceReq(c, p); break;
    case KADEMLIA2_SEARCH_NOTES_REQ: ++m_ctr.answeredOther; break;   // we store no notes: no results
    case KADEMLIA2_SEARCH_RES: onSearchRes(c, p); break;
    case KADEMLIA2_PUBLISH_KEY_REQ: onPublishKeyReq(c, p); break;
    case KADEMLIA2_PUBLISH_SOURCE_REQ: onPublishSourceReq(c, p); break;
    case KADEMLIA2_PUBLISH_NOTES_REQ: ++m_ctr.answeredOther; break;  // notes are not stored (eMule: answer only if stored)
    case KADEMLIA2_PUBLISH_RES: onPublishRes(c, p); break;
    case KADEMLIA2_PUBLISH_RES_ACK: break;
    case KADEMLIA_FIREWALLED_REQ: onFirewalledReq(c, p, false); break;
    case KADEMLIA_FIREWALLED2_REQ: onFirewalledReq(c, p, true); break;
    case KADEMLIA_FIREWALLED_RES: onFirewalledRes(c, p); break;
    case KADEMLIA_FIREWALLED_ACK_RES:
        if (p.isEmpty() && m_fwAsked.contains(c.ip)) ++m_fwAcks;
        break;
    case KADEMLIA_FINDBUDDY_REQ: onFindBuddyReq(c, p); break;
    case KADEMLIA_FINDBUDDY_RES: onFindBuddyRes(c, p); break;
    case KADEMLIA_CALLBACK_REQ: onCallbackReq(c, p); break;
    case KADEMLIA2_PING: onPing(c); break;
    case KADEMLIA2_PONG: onPong(c, p); break;
    case KADEMLIA2_FIREWALLUDP: onFirewallUdp(c, p); break;
    default: ++m_ctr.droppedMalformed; break;   // Kad1 and unknown opcodes
    }
}

bool KadNode::addContactFromHello(const Ctx &c, const HelloMsg &h, quint16 udpPort, bool fromHelloReq, bool *requestsAck)
{
    Q_UNUSED(fromHelloReq)
    if (requestsAck) *requestsAck = h.hasMisc && (h.misc & 0x04) && h.version >= KADEMLIA_VERSION8_49b;
    if (h.hasMisc && (h.misc & 0x01)) return false;   // UDP firewalled nodes are not added
    KadPeer p;
    p.id = h.id;
    p.ip = c.ip;
    p.udpPort = udpPort;
    p.tcpPort = h.tcpPort;
    p.version = h.version;
    bool verified = c.validKey;
    return m_routing->add(p, c.sk.key, c.sk.ip, verified, true, true, m_host->kadNowSecs(), ourEd2kIp());
}

void KadNode::onBootstrapReq(const Ctx &c)
{
    BootstrapRes r;
    r.id = m_id;
    r.tcpPort = m_host->kadTcpPort();
    r.version = KADEMLIA_VERSION;
    r.contacts = m_routing->bootstrapContacts(20);
    sendKad(c.ip, c.port, KADEMLIA2_BOOTSTRAP_RES, encodeBootstrapRes(r), nullptr, keyValue(c.sk), false);
    ++m_ctr.answeredBootstrap;
}

void KadNode::onBootstrapRes(const Ctx &c, const QByteArray &p)
{
    if (!onOutTrackList(c.ip, KADEMLIA2_BOOTSTRAP_REQ)) { ++m_ctr.droppedUnsolicited; return; }
    BootstrapRes r;
    if (!decodeBootstrapRes(p, &r)) { ++m_ctr.droppedMalformed; return; }
    const qint64 now = m_host->kadNowSecs();
    const bool assumeVerified = m_routing->count() == 0;
    if (m_bootstrap.isEmpty()) {
        bool v = c.validKey;
        KadPeer self;
        self.id = r.id; self.ip = c.ip; self.udpPort = c.port; self.tcpPort = r.tcpPort; self.version = r.version;
        m_routing->add(self, c.sk.key, c.sk.ip, v, true, false, now, ourEd2kIp());
    }
    int added = 0;
    for (const KadPeer &k : r.contacts) {
        bool v = assumeVerified;
        if (m_routing->add(k, 0, 0, v, false, false, now, ourEd2kIp())) ++added;
    }
    emit logMessage(QStringLiteral("bootstrap answer from %1:%2, %3 contacts (%4 new)").arg(userText(kadIpToString(c.ip)), QString::number(c.port), QString::number(r.contacts.size()), QString::number(added)));
    if (added) m_nextSelfLookup = qMin(m_nextSelfLookup, now + 1);
    // announce ourselves to the node that answered (eMule waits for the zone timers; in a sparse
    // network that takes minutes)
    sendMyDetails(KADEMLIA2_HELLO_REQ, c.ip, c.port, r.version, c.sk, r.version >= KADEMLIA_VERSION6_49aBETA ? &r.id : nullptr, false);
    emit statusChanged();
}

void KadNode::onHelloReq(const Ctx &c, const QByteArray &p)
{
    HelloMsg h;
    if (!decodeHello(p, &h) || h.version < 2) { ++m_ctr.droppedMalformed; return; }
    const quint16 udpPort = h.udpPortTag ? h.udpPortTag : c.port;
    const bool added = addContactFromHello(c, h, udpPort, true, nullptr);
    sendMyDetails(KADEMLIA2_HELLO_RES, c.ip, udpPort, h.version, c.sk, &h.id, added && !c.validKey);
    ++m_ctr.answeredHello;
    if (m_cfg.firewallChecks && m_externAskIps.size() < EXTERNAL_PORT_ASKIPS && h.version > KADEMLIA_VERSION5_48a)
        sendKad(c.ip, udpPort, KADEMLIA2_PING, QByteArray(), nullptr, keyValue(c.sk), true);
    if (m_recheckIp < KADEMLIAFIREWALLCHECKS) firewalledCheck(c.ip, udpPort, c.sk, h.version);
}

void KadNode::onHelloRes(const Ctx &c, const QByteArray &p)
{
    if (!onOutTrackList(c.ip, KADEMLIA2_HELLO_REQ)) { ++m_ctr.droppedUnsolicited; return; }
    HelloMsg h;
    if (!decodeHello(p, &h) || h.version < 2) { ++m_ctr.droppedMalformed; return; }
    const quint16 udpPort = h.udpPortTag ? h.udpPortTag : c.port;
    bool wantsAck = false;
    addContactFromHello(c, h, udpPort, false, &wantsAck);
    if (wantsAck && c.sk.key) {
        Writer w(17);
        w.bytes(m_id.toWire()).u8(0);
        sendKad(c.ip, udpPort, KADEMLIA2_HELLO_RES_ACK, w.data(), nullptr, keyValue(c.sk), false);
    }
    if (m_cfg.firewallChecks && m_externAskIps.size() < EXTERNAL_PORT_ASKIPS && h.version > KADEMLIA_VERSION5_48a)
        sendKad(c.ip, udpPort, KADEMLIA2_PING, QByteArray(), nullptr, keyValue(c.sk), true);
    if (m_recheckIp < KADEMLIAFIREWALLCHECKS) firewalledCheck(c.ip, udpPort, c.sk, h.version);
}

void KadNode::onHelloResAck(const Ctx &c, const QByteArray &p)
{
    if (p.size() < 17) { ++m_ctr.droppedMalformed; return; }
    if (!onOutTrackList(c.ip, KADEMLIA2_HELLO_RES)) { ++m_ctr.droppedUnsolicited; return; }
    if (!c.validKey) return;
    m_routing->verify(KadId::fromWire(p.left(16)), c.ip);
}

void KadNode::onReq(const Ctx &c, const QByteArray &p)
{
    KadReq q;
    if (!decodeKadReq(p, &q)) { ++m_ctr.droppedMalformed; return; }
    if (q.receiver != m_id) return;   // they think we are someone else (fresh KadID)
    // [kad-2] a node we do not know looks things up through us: the network has more to give, the sparse lookups
    // come back to their short intervals (it is not added: eMule adds no contact from a request either)
    if (contacts() < 30 && !m_routing->findByIp(c.ip, c.port)) m_sparseReset = true;
    KadRes r;
    r.target = q.target;
    const int want = qMin<int>(q.type, 32);
    r.contacts = m_routing->closest(q.target, 2, want);
    if (r.contacts.size() < want) {
        // a young table has few type ≤ 2 contacts yet: fill up with verified new ones (eMule: type ≤ 2 only)
        QSet<KadId> have;
        for (const KadPeer &p : std::as_const(r.contacts)) have.insert(p.id);
        for (const KadPeer &p : m_routing->closest(q.target, 3, want)) {
            if (r.contacts.size() >= want) break;
            if (!have.contains(p.id)) r.contacts.append(p);
        }
        std::sort(r.contacts.begin(), r.contacts.end(), [&](const KadPeer &a, const KadPeer &b) { return (a.id ^ q.target) < (b.id ^ q.target); });
    }
    sendKad(c.ip, c.port, KADEMLIA2_RES, encodeKadRes(r), nullptr, keyValue(c.sk), false);
    ++m_ctr.answeredReq;
}

void KadNode::onRes(const Ctx &c, const QByteArray &p)
{
    if (!onOutTrackList(c.ip, KADEMLIA2_REQ)) { ++m_ctr.droppedUnsolicited; return; }
    KadRes r;
    if (!decodeKadRes(p, &r)) { ++m_ctr.droppedMalformed; return; }
    Lookup *l = m_lookups.value(r.target);
    if (!l) return;   // lookup already gone
    const qint64 now = m_host->kadNowSecs();
    QList<KadPeer> results;
    for (const KadPeer &k : std::as_const(r.contacts)) {
        if (k.version <= 1) continue;
        if (!isGoodKadIpPort(k.ip, k.udpPort, m_cfg.allowLan)) continue;
        if (k.udpPort == 53 && k.version <= KADEMLIA_VERSION5_48a) continue;
        if (k.id == m_id) continue;   // [kad-2] ourselves in their answer: a request to ourselves would look like a new node
        if (l->type() == LookupType::NodeFwCheckUdp) {
            if (m_udpCandidates.size() < 64) m_udpCandidates.prepend(k);
            continue;
        }
        bool v = false;
        const bool added = m_routing->add(k, 0, 0, v, false, false, now, ourEd2kIp());
        if (added || m_routing->isAcceptable(k)) results.append(k);
    }
    if (!l->processResponse(this, c.ip, c.port, results)) { ++m_ctr.droppedUnsolicited; return; }
    if (m_lookupsUnanswered > 0) {   // [kad-2] answers again after lookups that got none: the network is back
        m_lookupsUnanswered = 0;
        m_sparseReset = true;
    }
    if (l->type() == LookupType::NodeFwCheckUdp) udpFwQueryNext();
}

void KadNode::sendSearchResults(const Ctx &c, const KadId &target, const QList<SearchResEntry> &results)
{
    SearchRes chunk;
    chunk.sender = m_id;
    chunk.target = target;
    int size = 2 + 34;
    auto flush = [&] {
        if (chunk.results.isEmpty()) return;
        sendKad(c.ip, c.port, KADEMLIA2_SEARCH_RES, encodeSearchRes(chunk), nullptr, keyValue(c.sk), false);
        chunk.results.clear();
        size = 2 + 34;
    };
    for (const SearchResEntry &e : results) {
        Writer w;
        writeKadTagList(w, e.tags);
        const int esz = 16 + int(w.size());
        if (size + esz > UDP_KAD_MAXFRAGMENT && !chunk.results.isEmpty()) flush();
        chunk.results.append(e);
        size += esz;
    }
    flush();
}

void KadNode::onSearchKeyReq(const Ctx &c, const QByteArray &p)
{
    SearchKeyReq q;
    if (!decodeSearchKeyReq(p, &q)) { ++m_ctr.droppedMalformed; return; }
    ++m_ctr.answeredSearch;
    emit incomingSearches(1);
    if (!m_cfg.storeIndex) return;
    if (!q.tree.isEmpty()) {
        bool valid = false;
        KadIndex::treeMatches(q.tree, QString(), {}, &valid);
        if (!valid) { ++m_ctr.droppedMalformed; return; }
    }
    const QList<SearchResEntry> res = m_index.keywordResults(q.target, q.tree, q.start, 300, m_host->kadNowSecs());
    if (!res.isEmpty()) sendSearchResults(c, q.target, res);
}

void KadNode::onSearchSourceReq(const Ctx &c, const QByteArray &p)
{
    SearchSourceReq q;
    if (!decodeSearchSourceReq(p, &q)) { ++m_ctr.droppedMalformed; return; }
    ++m_ctr.answeredSearch;
    if (!m_cfg.storeIndex) return;
    const QList<SearchResEntry> res = m_index.sourceResults(q.target, q.size, q.start, 300, m_host->kadNowSecs());
    if (!res.isEmpty()) sendSearchResults(c, q.target, res);
}

void KadNode::onSearchRes(const Ctx &c, const QByteArray &p)
{
    SearchRes r;
    if (!decodeSearchRes(p, &r)) { ++m_ctr.droppedMalformed; return; }
    Lookup *l = m_lookups.value(r.target);
    if (!l || !(l->type() == LookupType::Keyword || l->type() == LookupType::File)
        || !m_searchAsked.value(l->id()).contains(c.ip)) {
        ++m_ctr.droppedUnsolicited;
        return;
    }
    const KadPeer *from = l->triedPeerByIp(c.ip, c.port);
    const int before = l->answers();
    for (const SearchResEntry &e : std::as_const(r.results)) {
        if (l->type() == LookupType::Keyword) processKeywordResult(*l, from, e);
        else processSourceResult(*l, e);
    }
    if (l->trace && from) l->trace->addResults(from->id, l->answers() - before);   // [maps-1]
}

void KadNode::onPublishKeyReq(const Ctx &c, const QByteArray &p)
{
    if (udpFirewalled()) { ++m_ctr.publishRefused; return; }   // we must not index: give no (false) report
    PublishKeyReq q;
    if (!decodePublishKeyReq(p, &q)) { ++m_ctr.droppedMalformed; return; }
    const KadId dist = m_id ^ q.keyword;
    if (dist.chunk(0) > m_cfg.searchTolerance && !(m_cfg.allowLan && isLanIp(c.ip))) { ++m_ctr.publishRefused; return; }
    quint8 load = 100;
    const qint64 now = m_host->kadNowSecs();
    for (const PublishKeyEntry &e : std::as_const(q.entries)) {
        quint8 l = 100;
        if (m_cfg.storeIndex) m_index.addKeyword(q.keyword, e.file, c.ip, e.tags, now, &l);
        load = l;
    }
    PublishRes r;
    r.target = q.keyword;
    r.load = load;
    sendKad(c.ip, c.port, KADEMLIA2_PUBLISH_RES, encodePublishRes(r), nullptr, keyValue(c.sk), false);
    ++m_ctr.answeredPublish;
}

void KadNode::onPublishSourceReq(const Ctx &c, const QByteArray &p)
{
    if (udpFirewalled()) { ++m_ctr.publishRefused; return; }
    PublishSourceReq q;
    if (!decodePublishSourceReq(p, &q)) { ++m_ctr.droppedMalformed; return; }
    const KadId dist = m_id ^ q.file;
    if (dist.chunk(0) > m_cfg.searchTolerance && !(m_cfg.allowLan && isLanIp(c.ip))) { ++m_ctr.publishRefused; return; }
    quint8 load = 100;
    bool stored = !m_cfg.storeIndex;   // not storing: answer as eMule does under full load
    if (m_cfg.storeIndex) stored = m_index.addSource(q.file, q.source, c.ip, c.port, q.tags, m_host->kadNowSecs(), &load);
    if (!stored) { ++m_ctr.publishRefused; return; }
    PublishRes r;
    r.target = q.file;
    r.load = load;
    sendKad(c.ip, c.port, KADEMLIA2_PUBLISH_RES, encodePublishRes(r), nullptr, keyValue(c.sk), false);
    ++m_ctr.answeredPublish;
}

void KadNode::onPublishRes(const Ctx &c, const QByteArray &p)
{
    const bool key = onOutTrackList(c.ip, KADEMLIA2_PUBLISH_KEY_REQ);
    const bool src = !key && onOutTrackList(c.ip, KADEMLIA2_PUBLISH_SOURCE_REQ);
    if (!key && !src) { ++m_ctr.droppedUnsolicited; return; }
    PublishRes r;
    if (!decodePublishRes(p, &r)) { ++m_ctr.droppedMalformed; return; }
    if (Lookup *l = m_lookups.value(r.target)) {
        auto j = m_storeJobs.find(l->id());
        // [share-kad] an answer counts once per node (by address): a keyword goes to a node in up to 3 packets, each
        // answered, and before three answers of one node made "10 answers" after four nodes
        if ((l->type() == LookupType::StoreKeyword || l->type() == LookupType::StoreFile) && j != m_storeJobs.end()
            && j->asked.contains(c.ip) && !j->answered.contains(c.ip)) {
            const qint64 now = m_host->kadNowSecs();
            j->answered.insert(c.ip);
            if (!j->firstAnswer) {
                j->firstAnswer = now;
                if (l->type() == LookupType::StoreKeyword) ++m_ctr.keywordsPublished; else ++m_ctr.filesPublished;
            }
            if (l->type() == LookupType::StoreFile) {
                SrcPub &s = m_srcPub[j->file];
                if (s.storedAt < j->started || !s.storedAt) {   // the first answer of this store
                    s.storedAt = now;
                    s.reach = j->reach;
                    s.next = now + KADEMLIAREPUBLISHTIMES - kRepublishLead;
                    s.retryAt = 0;
                }
                s.nodes = quint16(qMin(j->answered.size(), 65535));
            } else {
                KwPub &k = m_kwPub[r.target];
                const int cls = j->askedCls.value(c.ip, 0) == 1 ? 1 : 0;   // the packets it got: with or without AICH
                for (const QByteArray &f : std::as_const(j->carried[cls]))
                    if (k.fileStoredAt.value(f) < j->started) k.fileStoredAt.insert(f, now);
                k.nodes = quint16(qMin(j->answered.size(), 65535));
            }
            m_pubDirty = true;
            l->addAnswers();
            if (const KadPeer *n = l->trace ? l->triedPeerByIp(c.ip, c.port) : nullptr) l->trace->addResults(n->id, 1);   // [maps-1]
        }
        if (l->type() == LookupType::StoreKeyword || l->type() == LookupType::StoreFile) {
            l->load += r.load;
            ++l->loadResponses;
        }
    }
    if (key) ++m_ctr.keywordPublishes; else ++m_ctr.sourcePublishes;
    if (r.hasOptions && (r.options & 0x01) && c.sk.key)
        sendKad(c.ip, c.port, KADEMLIA2_PUBLISH_RES_ACK, QByteArray(), nullptr, keyValue(c.sk), false);
}

void KadNode::onFirewalledReq(const Ctx &c, const QByteArray &p, bool v2)
{
    Firewalled2Req q;
    if ((v2 && p.size() < 19) || (!v2 && p.size() != 2) || !decodeFirewalled2Req(p, &q)) { ++m_ctr.droppedMalformed; return; }
    const QByteArray uh = v2 ? q.userHash.toHash() : QByteArray();
    if (!m_host->kadTcpFirewallCheck(kadIpToEd2k(c.ip), q.tcpPort, uh, q.connectOptions)) return;
    Writer w(4);
    w.u32(c.ip);
    sendKad(c.ip, c.port, KADEMLIA_FIREWALLED_RES, w.data(), nullptr, keyValue(c.sk), false);
    ++m_ctr.answeredFirewall;
}

void KadNode::onFirewalledRes(const Ctx &c, const QByteArray &p)
{
    if (p.size() != 4) { ++m_ctr.droppedMalformed; return; }
    if (!m_fwAsked.contains(c.ip)) { ++m_ctr.droppedUnsolicited; return; }
    Reader r(p);
    const quint32 ip = r.u32();
    if (ip && ip != m_kadIp) {
        m_kadIp = ip;
        emit logMessage(QStringLiteral("our public IP is %1 (from %2)").arg(userText(kadIpToString(ip)), userText(kadIpToString(c.ip))));
        emit statusChanged();
    }
    if (m_fwAsked.value(c.ip) == -2) return;   // [kad-2] its ACK came on our own connection: it counts for nothing
    ++m_fwAnswers[c.ip];
    ++m_recheckIp;
}

void KadNode::onTcpFirewallAck(quint32 ed2kIp, bool theirConnection)
{
    const quint32 ip = kadIpFromEd2k(ed2kIp);
    if (!m_fwAsked.contains(ip)) return;
    const qint64 state = m_fwAsked.value(ip);
    if (state == -1) return;   // [kad-2] its ACK was counted: one per tester (before, a repeated one counted again)
    if (!theirConnection) {
        // [kad-2] the tester had a connection with us that WE opened and sent the ACK there (aMule reuses it,
        // ClientList.cpp RequestTCP / BaseClient.cpp ConnectionEstablished): it says nothing about our port. Neither
        // open nor firewalled: this tester's answer is taken back (or never counted), so the check asks one more node
        if (state == -2) return;
        m_fwAsked[ip] = -2;
        m_recheckIp = qMax(0, m_recheckIp - m_fwAnswers.take(ip));
        emit logMessage(QStringLiteral("TCP firewall check: the answer of %1 came on a connection we opened, not counted")
                            .arg(userText(kadIpToString(ip))));
        return;
    }
    m_fwAsked[ip] = -1;   // counted (an ACK per asked IP)
    const bool was = firewalled();
    ++m_fwAcks;
    if (was != firewalled()) {
        emit logMessage(QStringLiteral("TCP firewall check passed, we are open"));
        emit statusChanged();
    }
}

void KadNode::onFindBuddyReq(const Ctx &c, const QByteArray &p)
{
    FindBuddyReq q;
    if (!decodeFindBuddyReq(p, &q)) { ++m_ctr.droppedMalformed; return; }
    if (!m_cfg.buddies || firewalled() || udpFirewalled() || !m_udpVerified) return;
    // [kad-616] the host refuses while it serves a buddy, unless the request is that node's own (it gave the link up)
    if (!m_host->kadIncomingBuddy(kadIpToEd2k(c.ip), q.tcpPort, q.userHash.toHash())) return;
    FindBuddyRes r;
    r.check = q.buddyId;
    r.userHash = KadId::fromHash(m_host->kadUserHash());
    r.tcpPort = m_host->kadTcpPort();
    if (c.sk.key) { r.hasOptions = true; r.connectOptions = connectOptions(false); }
    sendKad(c.ip, c.port, KADEMLIA_FINDBUDDY_RES, encodeFindBuddyRes(r), nullptr, keyValue(c.sk), false);
    ++m_ctr.answeredBuddy;
}

void KadNode::onFindBuddyRes(const Ctx &c, const QByteArray &p)
{
    if (!onOutTrackList(c.ip, KADEMLIA_FINDBUDDY_REQ)) { ++m_ctr.droppedUnsolicited; return; }
    FindBuddyRes r;
    if (!decodeFindBuddyRes(p, &r)) { ++m_ctr.droppedMalformed; return; }
    if ((r.check ^ KadId::allOnes()) != m_id || hasBuddy()) return;
    ++m_ctr.buddyOffers;
    traceBuddyOffer(c.ip, c.port);   // [maps-1]
    // [share-kad] every offer of a search waits its turn: one connect at a time, the next when it fails
    const quint32 ed2kIp = kadIpToEd2k(c.ip);
    for (const BuddyOffer &o : std::as_const(m_buddyOffers)) if (o.ed2kIp == ed2kIp) return;
    if (m_buddyConnectPending && m_buddyConnectIp == ed2kIp) return;
    BuddyOffer o;
    o.ed2kIp = ed2kIp;
    o.tcpPort = r.tcpPort;
    o.udpPort = c.port;
    o.userHash = r.userHash.toHash();
    o.crypt = r.connectOptions;
    o.at = m_host->kadNowSecs();
    m_buddyOffers.append(o);
    emit logMessage(QStringLiteral("buddy offer received (search %1, %2 offer(s) this session)").arg(QString::number(m_buddySeries), QString::number(m_ctr.buddyOffers)));
    tryNextBuddyOffer(o.at);
}

// [share-kad] connect to the oldest waiting offer that is still fresh; the host refusing at once is a failure too
void KadNode::tryNextBuddyOffer(qint64 now)
{
    if (m_buddyConnectPending || hasBuddy() || !m_running) return;
    while (!m_buddyOffers.isEmpty()) {
        const BuddyOffer o = m_buddyOffers.takeFirst();
        if (now - o.at > kBuddyOfferMaxAge) {
            ++m_ctr.buddyConnectFailures;
            emit logMessage(QStringLiteral("buddy connect failed: the offer is %1 s old, the node no longer waits for us").arg(now - o.at));
            continue;
        }
        if (m_host->kadRequestBuddy(o.ed2kIp, o.tcpPort, o.udpPort, o.userHash, o.crypt)) {
            m_buddyConnectPending = true;
            m_buddyConnectIp = o.ed2kIp;
            m_buddyConnectSince = now;
            return;
        }
        ++m_ctr.buddyConnectFailures;
        emit logMessage(QStringLiteral("buddy connect failed: not started, %1 more offer(s) waiting").arg(m_buddyOffers.size()));
    }
}

void KadNode::buddyConnectFailed(quint32 ed2kIp, const QString &why)
{
    if (!m_buddyConnectPending || ed2kIp != m_buddyConnectIp) return;
    m_buddyConnectPending = false;
    m_buddyConnectIp = 0;
    ++m_ctr.buddyConnectFailures;
    emit logMessage(QStringLiteral("buddy connect failed: %1, %2 more offer(s) waiting").arg(why, QString::number(m_buddyOffers.size())));
    tryNextBuddyOffer(m_host->kadNowSecs());
    emit statusChanged();
}

void KadNode::noteCallback(CallbackEvent e)
{
    switch (e) {
    case CallbackEvent::Relayed: ++m_ctr.callbacksRelayed; break;
    case CallbackEvent::Taken: ++m_ctr.callbacksTaken; break;
    case CallbackEvent::Dropped: ++m_ctr.callbacksDropped; break;
    case CallbackEvent::Connected: ++m_ctr.callbackConnects; break;
    case CallbackEvent::ConnectFailed: ++m_ctr.callbackConnectFailures; break;
    }
}

void KadNode::onCallbackReq(const Ctx &c, const QByteArray &p)
{
    CallbackReq q;
    if (!decodeCallbackReq(p, &q)) { ++m_ctr.droppedMalformed; return; }
    if (m_host->kadRelayCallback(q.buddyId.toWire(), q.fileId.toWire(), c.ip, q.tcpPort)) {
        ++m_ctr.answeredBuddy;
        ++m_ctr.callbacksRelayed;   // [share-kad] the plugin logs it
    }
}

void KadNode::onPing(const Ctx &c)
{
    Writer w(2);
    w.u16(c.port);
    sendKad(c.ip, c.port, KADEMLIA2_PONG, w.data(), nullptr, keyValue(c.sk), false);
    ++m_ctr.answeredPing;
}

void KadNode::onPong(const Ctx &c, const QByteArray &p)
{
    if (p.size() < 2) { ++m_ctr.droppedMalformed; return; }
    if (!onOutTrackList(c.ip, KADEMLIA2_PING)) { ++m_ctr.droppedUnsolicited; return; }
    if (m_externAskIps.size() >= EXTERNAL_PORT_ASKIPS || m_externAskIps.contains(c.ip)) return;
    Reader r(p);
    const quint16 port = r.u16();
    m_externAskIps.append(c.ip);
    if (m_externPorts.contains(port)) {
        m_externPort = port;
        while (m_externAskIps.size() < EXTERNAL_PORT_ASKIPS) m_externAskIps.append(0);
        emit logMessage(QStringLiteral("external UDP port %1 (internal %2)").arg(port).arg(m_host->kadUdpPort()));
    } else {
        m_externPorts.append(port);
        if (m_externAskIps.size() >= EXTERNAL_PORT_ASKIPS) m_externPort = 0;   // unreliable
    }
    udpFwQueryNext();
}

void KadNode::onFirewallUdp(const Ctx &c, const QByteArray &p)
{
    FirewallUdpMsg m;
    if (!decodeFirewallUdp(p, &m)) { ++m_ctr.droppedMalformed; return; }
    auto it = m_udpTesters.find(c.ip);
    if (it == m_udpTesters.end()) { ++m_ctr.droppedUnsolicited; return; }
    if (it.value()) return;   // second answer of the same test
    it.value() = true;
    if (m_udpChecksFinished >= UDP_FIREWALLTEST_CLIENTSTOASK) return;
    m_udpChecksRunning = qMax(0, m_udpChecksRunning - 1);
    const quint16 intern = m_host->kadUdpPort();
    if (m.error == 0 && m.port && (m.port == intern || m.port == m_externPort)) {
        m_udpFirewalled = false;
        m_udpVerified = true;
        m_udpTimedOut = false;
        m_udpChecksFinished = UDP_FIREWALLTEST_CLIENTSTOASK;
        m_udpCandidates.clear();
        emit logMessage(QStringLiteral("UDP firewall test passed (port %1 reachable)").arg(m.port));
        emit statusChanged();
        return;
    }
    if (m.error == 0) {
        if (++m_udpChecksFinished >= UDP_FIREWALLTEST_CLIENTSTOASK) {
            m_udpFirewalled = true;
            m_udpVerified = true;
            emit statusChanged();
        }
    }
    udpFwQueryNext();
}

void KadNode::answerUdpFirewallCheck(quint32 ed2kIp, quint16 internPort, quint16 externPort, quint32 senderKey, bool alreadyKnown)
{
    if (!m_running || internPort == 0) return;
    const quint32 ip = kadIpFromEd2k(ed2kIp);
    const bool known = alreadyKnown || (m_routing && m_routing->findByIp(ip));
    FirewallUdpMsg m;
    m.error = known ? 1 : 0;
    m.port = internPort;
    sendKad(ip, internPort, KADEMLIA2_FIREWALLUDP, encodeFirewallUdp(m), nullptr, senderKey, false);
    if (externPort && externPort != internPort) {
        m.port = externPort;
        sendKad(ip, externPort, KADEMLIA2_FIREWALLUDP, encodeFirewallUdp(m), nullptr, senderKey, false);
    }
    ++m_ctr.answeredFirewall;
}

void KadNode::onUdpFirewallCheckFailed(quint32 ed2kIp)
{
    const quint32 ip = kadIpFromEd2k(ed2kIp);
    auto it = m_udpTesters.find(ip);
    if (it == m_udpTesters.end() || it.value()) return;
    it.value() = true;
    m_udpChecksRunning = qMax(0, m_udpChecksRunning - 1);
    udpFwQueryNext();
}

void KadNode::udpFwQueryNext()
{
    if (!m_running || !m_routing) return;   // [glue-2] a peer connection closing after stop() (crash at exit)
    if (!m_cfg.firewallChecks || m_udpChecksFinished >= UDP_FIREWALLTEST_CLIENTSTOASK) return;
    if (m_udpChecksRunning + m_udpChecksFinished >= UDP_FIREWALLTEST_CLIENTSTOASK) return;
    if (m_externAskIps.size() < EXTERNAL_PORT_ASKIPS) return;   // wait until we know our external port
    while (!m_udpCandidates.isEmpty()) {
        const KadPeer k = m_udpCandidates.takeFirst();
        if (k.version <= KADEMLIA_VERSION5_48a || k.id == m_id || k.ip == m_kadIp || !k.tcpPort) continue;
        if (m_udpTesters.contains(k.ip) || m_contactedIps.contains(k.ip) || m_routing->findByIp(k.ip)) continue;
        if (m_host->kadUdpFirewallCheck(kadIpToEd2k(k.ip), k.tcpPort, m_host->kadUdpPort(), m_externPort,
                                        verifyKeyFor(kadIpToEd2k(k.ip)))) {
            m_udpTesters.insert(k.ip, false);
            ++m_udpChecksRunning;
            emit logMessage(QStringLiteral("UDP firewall test requested from %1:%2").arg(userText(kadIpToString(k.ip)), QString::number(k.tcpPort)));
            break;
        }
    }
}

void KadNode::buddyConnected(quint32 ed2kIp, quint16 udpPort)
{
    m_buddyIp = ed2kIp;
    m_buddyPort = udpPort;
    m_buddySearchFailed = false;
    m_buddyWasLost = false;
    // [share-kad] the search is over: the offers left are not needed, running buddy lookups stop
    m_buddyConnectPending = false;
    m_buddyConnectIp = 0;
    m_buddyOffers.clear();
    const qint64 now = m_host->kadNowSecs();
    for (Lookup *l : std::as_const(m_lookups)) if (l->type() == LookupType::FindBuddy) l->prepareToStop(now);
    ++m_ctr.buddiesFound;
    // [iss-11] M2 entries made before name another buddy (or none): no longer alive (srcAlive compares what an entry
    // says with currentReach()), so they are due, the longest waiting first; [share-kad] a file that got no answer
    // through the old buddy is tried again too
    for (auto it = m_srcPub.begin(); it != m_srcPub.end(); ++it) it->retryAt = 0;
    emit logMessage(QStringLiteral("buddy found after %1 search(es), we can be reached through it").arg(qMax(1, m_buddySeries)));
    m_buddySeries = 0;
    m_buddyRegions.clear();
    emit statusChanged();
}

void KadNode::buddyLost()
{
    if (!m_buddyIp) return;
    m_buddyIp = 0;
    m_buddyPort = 0;
    ++m_ctr.buddiesLost;
    m_buddyWasLost = true;
    // [share-kad] look for another at once (eMule: ClientList.cpp SetFindBuddy when the buddy goes; 6.01 waited 30 s)
    m_nextFindBuddy = m_host->kadNowSecs();
    m_buddySeries = 0;
    m_buddyRegions.clear();
    // [iss-11] M2: the source entries we stored while firewalled point at this buddy: nobody can call us through
    // them any more (srcAlive: no longer alive); published again with the next buddy
    for (auto it = m_srcPub.begin(); it != m_srcPub.end(); ++it) it->retryAt = 0;
    emit logMessage(QStringLiteral("buddy lost, looking for another one now"));
    emit statusChanged();
}

bool KadNode::checkCallback(const QByteArray &checkWire, const QByteArray &fileWire) const
{
    if (checkWire.size() != 16 || fileWire.size() != 16) return false;
    // [kad-4] the check is the buddy ID the downloader read from our TAG_BUDDYHASH. eMule (and OctoMX) write that tag as
    // the hex of the ID's wire bytes (Search.cpp: md4str(uBuddyID.GetData())) and read it back so; aMule writes and reads
    // the hex of its big-endian bytes (ToByteArray / SetValueBE). An aMule downloader so sends our ID with the bytes of
    // each 32-bit word reversed, and no buddy looks at it (Process_KADEMLIA_CALLBACK_REQ: "JOHNTODO"): its callback
    // came through and was dropped here (kad-4, aMule 2.3.3). Both are our buddy ID: either is taken.
    const KadId buddy = buddyId();
    if (checkWire != buddy.toWire() && checkWire != buddy.toHash()) return false;
    // [share-ed2k] 1c as eMule (OP_CALLBACK: the shared files, else the download queue): a file still downloading too
    const QByteArray file = KadId::fromWire(fileWire).toHash();
    return m_shared.contains(file) || m_host->kadServesFile(file);
}

bool KadNode::sendCallbackRequest(quint32 buddyEd2kIp, quint16 buddyPort, const QByteArray &buddyIdWire, const QByteArray &fileHash)
{
    if (!connected() || buddyIdWire.size() != 16 || fileHash.size() != 16) return false;
    CallbackReq q;
    q.buddyId = KadId::fromWire(buddyIdWire);
    q.fileId = KadId::fromHash(fileHash);
    q.tcpPort = m_host->kadTcpPort();
    return sendKad(kadIpFromEd2k(buddyEd2kIp), buddyPort, KADEMLIA_CALLBACK_REQ, encodeCallbackReq(q), nullptr, 0, true);
}

// ---------------------------------------------------------------- lookups
Lookup *KadNode::startLookup(LookupType type, const KadId &target)
{
    if (!m_running || m_lookups.contains(target) || m_lookups.size() >= 64) return nullptr;
    QList<KadPeer> start = m_routing->closest(target, 3, 50, true);
    if (start.isEmpty()) start = m_routing->closest(target, 3, 50, false);
    if (start.isEmpty()) return nullptr;
    auto *l = new Lookup(type, target, m_id, m_host->kadNowSecs(), m_nextLookupId++);
    m_lookups.insert(target, l);
    ++m_ctr.lookups;   // [kad-2]
    traceStart(l);     // [maps-1]
    l->start(this, start);
    return l;
}

void KadNode::lookupSendRequest(Lookup &l, const KadPeer &peer, quint8 count)
{
    // [kad-616] r5 a store lookup asks a node only while it can take the request with kStoreReqHeadroom to spare: before,
    // only the first nodes were checked (storeStartFits) and a lookup's later steps went to whatever node came next, which
    // right after a start (about 20 contacts) reached 12 a minute to one node (publishPaceInsideNodeLimits, "just started").
    // Not sent: the lookup takes it as a node that did not answer and goes on with the others
    if ((l.type() == LookupType::StoreFile || l.type() == LookupType::StoreKeyword)
        && !outAllowed(peer.ip, KADEMLIA2_REQ, 1 + kStoreReqHeadroom)) {
        ++m_ctr.storeRequestsHeld;
        return;
    }
    KadReq q;
    q.type = count;
    q.target = l.target();
    q.receiver = peer.id;
    if (sendToPeer(peer, KADEMLIA2_REQ, encodeKadReq(q), true) && l.trace) l.trace->asked(peer);   // [maps-1]
}

void KadNode::lookupReached(Lookup &l, const KadPeer &peer)
{
    auto reached = [&] { if (l.trace) l.trace->reached(peer.id); };   // [maps-1]
    auto asked = [&] { m_searchAsked[l.id()].insert(peer.ip); reached(); };
    switch (l.type()) {
    case LookupType::Keyword: {
        if (peer.version < 3) return;
        SearchKeyReq q;
        q.target = l.target();
        q.tree = l.searchTree;
        asked();
        sendToPeer(peer, KADEMLIA2_SEARCH_KEY_REQ, encodeSearchKeyReq(q), true);
        return;
    }
    case LookupType::File: {
        if (peer.version < 3) return;
        SearchSourceReq q;
        q.target = l.target();
        q.size = quint64(l.fileSize);
        asked();
        sendToPeer(peer, KADEMLIA2_SEARCH_SOURCE_REQ, encodeSearchSourceReq(q), true);
        return;
    }
    case LookupType::StoreKeyword: {
        if (l.answers() > l.total()) { l.prepareToStop(m_host->kadNowSecs()); return; }
        if (peer.version < 2) return;
        auto j = m_storeJobs.find(l.id());
        if (j == m_storeJobs.end()) { l.prepareToStop(m_host->kadNowSecs()); return; }
        if (j->asked.contains(peer.ip)) return;
        ++j->reached;
        const int cls = peer.version >= KADEMLIA_VERSION9_50a ? 1 : 0;   // AICH tags for 0.50a and later
        if (!j->built[cls]) buildKeywordPackets(l, *j, cls);
        const QList<QByteArray> &payloads = j->payloads[cls];
        if (payloads.isEmpty()) { l.prepareToStop(m_host->kadNowSecs()); return; }
        // [share-kad] all of this keyword's packets or none: a node that got packets of ours of this kind in the last
        // minute takes only what its limit leaves, and a part would be dropped there
        if (!outAllowed(peer.ip, KADEMLIA2_PUBLISH_KEY_REQ, int(payloads.size()))) return;
        for (const QByteArray &pl : payloads) sendToPeer(peer, KADEMLIA2_PUBLISH_KEY_REQ, pl, true);
        j->asked.insert(peer.ip);
        reached();
        j->askedCls.insert(peer.ip, cls);
        return;
    }
    case LookupType::StoreFile: {
        if (l.answers() > l.total()) { l.prepareToStop(m_host->kadNowSecs()); return; }
        if (peer.version < 4) return;
        auto it = m_shared.constFind(l.target().toHash());
        auto j = m_storeJobs.find(l.id());
        if (it == m_shared.cend() || j == m_storeJobs.end()) { l.prepareToStop(m_host->kadNowSecs()); return; }
        // [share-kad] the entry says how to reach us: the way of the lookup's start, or the lookup ends (an entry made
        // with another way would be recorded as this one)
        const Reach r = currentReach();
        if (!r.via || r.via != j->reach.via || r.port != j->reach.port || (r.ip && j->reach.ip && r.ip != j->reach.ip)) {
            l.prepareToStop(m_host->kadNowSecs());
            return;
        }
        if (!j->reach.ip) j->reach.ip = r.ip;   // learned meanwhile
        if (j->asked.contains(peer.ip)) return;
        ++j->reached;
        if (!outAllowed(peer.ip, KADEMLIA2_PUBLISH_SOURCE_REQ)) return;
        const mx::SharedFile &f = *it;
        TagList tags;
        const bool big = f.size > OLD_MAX_FILE_SIZE;
        using V = KadPublishState::Via;
        if (r.via == quint8(V::Open)) {
            tags << Tag::makeInt(TAG_SOURCETYPE, big ? 4 : 1) << Tag::makeInt(TAG_SOURCEPORT, m_host->kadTcpPort());
        } else if (r.via == quint8(V::DirectCallback)) {
            tags << Tag::makeInt(TAG_SOURCETYPE, 6) << Tag::makeInt(TAG_SOURCEPORT, m_host->kadTcpPort());
        } else {
            tags << Tag::makeInt(TAG_SOURCETYPE, big ? 5 : 3) << Tag::makeInt(TAG_SERVERIP, m_buddyIp)
                 << Tag::makeInt(TAG_SERVERPORT, m_buddyPort)
                 << Tag::makeStr(TAG_BUDDYHASH, buddyHashTag())
                 << Tag::makeInt(TAG_SOURCEPORT, m_host->kadTcpPort());
        }
        tags << Tag::makeInt(TAG_FILESIZE, quint64(f.size)) << Tag::makeInt(TAG_ENCRYPTION, connectOptions(true));
        PublishSourceReq q;
        q.file = l.target();
        q.source = KadId::fromHash(m_host->kadUserHash());
        q.tags = tags;
        if (sendToPeer(peer, KADEMLIA2_PUBLISH_SOURCE_REQ, encodePublishSourceReq(q), true)) { j->asked.insert(peer.ip); reached(); }
        return;
    }
    case LookupType::FindBuddy: {
        if (l.answers() > l.total() || hasBuddy()) { l.prepareToStop(m_host->kadNowSecs()); return; }
        // [share-kad] a node asked in the last 20 min is not asked again (another search's region can overlap), and
        // never more than kBuddyRequestsPerHour in an hour
        const qint64 nowMs = m_host->kadNowMs();
        const auto asked = m_buddyAsked.constFind(peer.ip);
        if (asked != m_buddyAsked.cend() && nowMs - asked.value() < kBuddyAskSameNodeSecs * 1000) return;
        if (buddyRequestsLastHour(nowMs) >= kBuddyRequestsPerHour) { l.prepareToStop(m_host->kadNowSecs()); return; }
        if (!outAllowed(peer.ip, KADEMLIA_FINDBUDDY_REQ)) return;
        FindBuddyReq q;
        // the ID the buddy keeps for us and a downloader names in its callback (TAG_BUDDYHASH): always our ID inverted,
        // whatever region the lookup went to (eMule sends its target, which is that ID: Search.cpp FINDBUDDY)
        q.buddyId = buddyId();
        q.userHash = KadId::fromHash(m_host->kadUserHash());
        q.tcpPort = m_host->kadTcpPort();
        if (!sendToPeer(peer, KADEMLIA_FINDBUDDY_REQ, encodeFindBuddyReq(q), true)) return;
        reached();
        m_buddyAsked.insert(peer.ip, nowMs);
        m_buddyReqTimes.append(nowMs);
        ++m_ctr.buddyRequests;
        l.addAnswers();
        return;
    }
    default:
        return;
    }
}

void KadNode::lookupFinished(Lookup *l)
{
    const qint64 now = m_host->kadNowSecs();
    m_searchAsked.remove(l->id());
    switch (l->type()) {
    case LookupType::NodeComplete:
        if (!m_publishAllowed) {
            m_publishAllowed = true;
            emit logMessage(QStringLiteral("self lookup done (%1 answers), publishing enabled").arg(l->answers()));
        }
        break;
    case LookupType::Keyword: {
        auto it = m_queries.find(l->queryId);
        if (it != m_queries.end()) {
            it->lookups.remove(l->id());
            bool pending = false;
            for (const auto &pl : std::as_const(m_pendingKeywordLookups)) if (pl.first == l->queryId) pending = true;
            if (it->lookups.isEmpty() && !pending && !it->done) {
                it->done = true;
                const quint32 qid = it.key();
                emit logMessage(QStringLiteral("search \"%1\" done, %2 result(s)").arg(userText(it->q.text), QString::number(it->hits)));
                m_queries.erase(it);
                emit searchDone(qid);
            }
        }
        break;
    }
    case LookupType::File: {
        for (Download &d : m_downloads) {
            if (d.lookupId != l->id()) continue;
            d.lookupId = 0;
            d.nextSearch = now + (l->answers() > 0 ? KADEMLIAREASKTIME : 600);
            emit logMessage(QStringLiteral("source lookup for %1 done, %2 source(s), %3 nodes answered")
                                .arg(d.name.isEmpty() ? toHex(d.hash) : userText(d.name), QString::number(l->answers()), QString::number(l->responses())));
        }
        break;
    }
    case LookupType::FindBuddy:   // [iss-11] evidence: how many asked, how many offered
        // [share-kad] an offer still being tried is not a failed search
        if (!hasBuddy() && !m_buddyConnectPending && m_buddyOffers.isEmpty()) m_buddySearchFailed = true;   // L-c
        // [share-kad] with the totals the Connection Test's Buddy row shows (the search number restarts with each buddy)
        emit logMessage(QStringLiteral("buddy search %1 done: %2 asked, %3 (since start: %4 searches, %5 requests, %6 offers)")
                            .arg(QString::number(m_buddySeries), mx::countNoun(l->answers(), QStringLiteral("node")),
                                 hasBuddy() ? QStringLiteral("buddy found") : QStringLiteral("no buddy yet"),
                                 QString::number(m_ctr.buddySearches), QString::number(m_ctr.buddyRequests), QString::number(m_ctr.buddyOffers)));
        break;
    case LookupType::StoreFile:
    case LookupType::StoreKeyword:
        storeFinished(*l, now);   // [share-kad]
        break;
    // [kad-3] NodeFwCheckUdp: no new lookup when one ends without a tester. aMule and eMule start one per test
    // (ReCheckFirewallUDP at the start and the hourly recheck, or Connected() at the first contact,
    // UDPFirewallTester.cpp) and leave the verdict to the 6 minute timeout; repeating it every 18 to 45 s for the
    // rest of the hour sent a small network about 3 KADEMLIA2_REQ a minute for nothing
    default:
        break;
    }
}

// [share-kad] the PUBLISH_KEY_REQ payloads of a keyword lookup, for nodes with (cls 1) or without AICH tags: at most
// kKeyPacketsPerNode packets of at most kKeyEntriesPerPacket entries, each at most kMaxKadFrame bytes as sent (packed).
// Files that do not fit go in the keyword's next lookup (kKeywordFollowUp later); before, a keyword of 150 files with
// long names went to one node in up to 13 packets of 3,800 bytes, of which an eMule or aMule receiver took 3
void KadNode::buildKeywordPackets(Lookup &l, StoreJob &j, int cls)
{
    const bool first = !j.built[0] && !j.built[1];
    j.built[cls] = true;
    QList<PublishKeyEntry> entries;
    QList<QByteArray> hashes;
    for (const KadId &fid : std::as_const(l.fileIds)) {
        const QByteArray h = fid.toHash();
        auto it = m_shared.constFind(h);
        if (it == m_shared.cend()) continue;
        PublishKeyEntry e;
        e.file = fid;
        e.tags = keywordTagsFor(*it, cls ? KADEMLIA_VERSION9_50a : KADEMLIA_VERSION8_49b);
        entries.append(e);
        hashes.append(h);
    }
    int i = 0;
    while (i < entries.size() && j.payloads[cls].size() < kKeyPacketsPerNode) {
        int n = qMin<int>(kKeyEntriesPerPacket, int(entries.size()) - i);
        QByteArray payload;
        int size = 0;
        for (;;) {
            PublishKeyReq q;
            q.keyword = l.target();
            q.entries = entries.mid(i, n);
            payload = encodePublishKeyReq(q);
            size = int(kadFrame(KADEMLIA2_PUBLISH_KEY_REQ, payload).size());
            if (size <= kMaxKadFrame || n == 1) break;
            n = qMax(1, qMin(n - 1, int(qint64(n) * kMaxKadFrame / size)));   // shrink in proportion, at least by one
        }
        if (size > kMaxKadFrame) { ++i; continue; }   // one entry alone too big (a name of thousands of bytes): left out
        j.payloads[cls].append(payload);
        j.carried[cls] += hashes.mid(i, n);
        i += n;
    }
    if (first) m_ctr.keywordFilesDeferred += quint64(entries.size() - j.carried[cls].size());
}

// [share-kad] a store lookup ended: the state of its file or keyword, a debug line and the counters
void KadNode::storeFinished(Lookup &l, qint64 now)
{
    auto it = m_storeJobs.find(l.id());
    if (it == m_storeJobs.end()) return;
    const StoreJob j = *it;
    m_storeJobs.erase(it);
    ++m_ctr.storesDone;
    m_ctr.storeNodes += quint64(j.answered.size());
    if (j.answered.isEmpty()) ++m_ctr.storesUnanswered;
    static const char *const kVia[] = {"-", "open", "direct callback", "buddy"};
    const QString took = QString::number(now - j.started);
    // nodes in reach, none asked (each one's limit for our packets was full): soon again; else (no answer, or no node
    // in reach) in an hour
    const qint64 retry = now + (j.asked.isEmpty() && j.reached > 0 ? kKeywordFollowUp : kRetryNoAnswer);
    if (l.type() == LookupType::StoreFile) {
        SrcPub &s = m_srcPub[j.file];
        // a lookup ended by a change of the way we are reached (a buddy change) did not fail: due at once, the new way
        const Reach cur = currentReach();
        const bool sameWay = cur.via == j.reach.via && cur.port == j.reach.port && (!cur.ip || !j.reach.ip || cur.ip == j.reach.ip);
        if (j.answered.isEmpty() && sameWay) s.retryAt = retry;
        m_pubDirty = true;
        emit debugMessage(QStringLiteral("source %1: stored on %2 of %3 nodes asked, %4 s, %5")
                              .arg(QString::fromLatin1(j.file.toHex().left(8)), QString::number(j.answered.size()),
                                   QString::number(j.asked.size()), took, QLatin1String(kVia[qMin<int>(j.reach.via, 3)])));
    } else {
        KwPub &k = m_kwPub[l.target()];
        // the files that did not fit follow kKeywordFollowUp later (the same nodes: their limit counts a minute); a
        // keyword no node took is tried again in an hour; the rest when its entries are due (computed in publishTick)
        k.next = j.answered.isEmpty() ? retry : now + kKeywordFollowUp;
        m_pubDirty = true;
        const int carried = int(qMax(j.carried[0].size(), j.carried[1].size()));
        emit debugMessage(QStringLiteral("keyword %1: %2 of %3 files stored on %4 of %5 nodes asked, %6 s")
                              .arg(l.target().toHex().left(8), QString::number(carried), QString::number(l.fileIds.size()),
                                   QString::number(j.answered.size()), QString::number(j.asked.size()), took));
    }
}

TagList KadNode::keywordTagsFor(const mx::SharedFile &f, quint8 targetVersion) const
{
    TagList tags;
    tags << Tag::makeStr(TAG_FILENAME, f.name);
    if (f.size > OLD_MAX_FILE_SIZE) {
        Tag t; t.type = TAGTYPE_BSOB; t.id = TAG_FILESIZE;
        Writer w; w.u64(quint64(f.size)); t.blob = w.take();
        tags << t;
    } else {
        tags << Tag::makeInt(TAG_FILESIZE, quint64(f.size));
    }
    tags << Tag::makeInt(TAG_SOURCES, 1);
    if (targetVersion >= KADEMLIA_VERSION9_50a && f.hashes.aich.size() == 20) {
        Tag t; t.type = TAGTYPE_BSOB; t.id = TAG_KADAICHHASHPUB; t.blob = f.hashes.aich;
        tags << t;
    }
    const QString type = ed2kTypeForMedia(f.type != mx::MediaType::Any ? f.type : mx::mediaTypeForFileName(f.name));
    if (!type.isEmpty()) tags << Tag::makeStr(TAG_FILETYPE, type);
    if (f.durationSec > 0) tags << Tag::makeInt(TAG_MEDIA_LENGTH, quint64(f.durationSec));
    if (f.bitrateKbps > 0) tags << Tag::makeInt(TAG_MEDIA_BITRATE, quint64(f.bitrateKbps));
    return tags;
}

// ---------------------------------------------------------------- results
void KadNode::processKeywordResult(Lookup &l, const KadPeer *from, const SearchResEntry &e)
{
    auto qit = m_queries.find(l.queryId);
    if (qit == m_queries.end()) return;
    Query &q = *qit;
    const quint8 fromVersion = from ? from->version : 0;
    QString name, type, codec, artist, album, title;
    quint64 size = 0;
    int length = -1, bitrate = -1, avail = -1, complete = -1;
    quint32 publishInfo = 0;
    QList<QPair<int, QByteArray>> aichs;
    for (const Tag &t : e.tags) {
        if (!t.name.isEmpty()) continue;
        switch (t.id) {
        case TAG_FILENAME: if (t.isStr()) name = t.str; break;
        case TAG_FILESIZE: { TagList one{t}; size = kadTagFileSize(one); break; }
        case TAG_FILETYPE: if (t.isStr()) type = t.str.left(16); break;
        case TAG_MEDIA_ARTIST: if (t.isStr()) artist = t.str.left(128); break;
        case TAG_MEDIA_ALBUM: if (t.isStr()) album = t.str.left(128); break;
        case TAG_MEDIA_TITLE: if (t.isStr()) title = t.str.left(128); break;
        case TAG_MEDIA_LENGTH: if (t.isInt()) length = int(qMin<quint64>(t.num, 0x7FFFFFFF)); break;
        case TAG_MEDIA_BITRATE: if (t.isInt()) bitrate = int(qMin<quint64>(t.num, 100000)); break;
        case TAG_MEDIA_CODEC: if (t.isStr()) codec = t.str.left(32); break;
        case TAG_SOURCES: if (t.isInt()) avail = t.num > 65500 ? 0 : int(t.num); break;
        case TAG_COMPLETE_SOURCES: if (t.isInt()) complete = t.num > 65500 ? 0 : int(t.num); break;
        case TAG_PUBLISHINFO: if (t.isInt() && fromVersion >= KADEMLIA_VERSION6_49aBETA) publishInfo = quint32(t.num); break;
        case TAG_KADAICHHASHRESULT:
            if (fromVersion >= KADEMLIA_VERSION9_50a && (t.type == TAGTYPE_BSOB || t.type == TAGTYPE_BLOB)) {
                Reader r(t.blob);
                const quint8 n = r.u8();
                for (int i = 0; i < n && r.ok(); ++i) {
                    const quint8 pop = r.u8();
                    const QByteArray h = r.bytes(20);
                    if (r.ok() && pop > 0) aichs.append({pop, h});
                }
                if (!r.ok()) aichs.clear();
            }
            break;
        default: break;
        }
    }
    if (name.trimmed().isEmpty() || size == 0 || size > quint64(MAX_FILE_SIZE)) return;
    // eMule: the keyword we searched for must be one of the file name's words
    if (!kadGetWords(name).contains(l.name)) return;
    if (!kadResultMatches(q.q, q.plan.expr, name, qint64(size), type, bitrate)) return;
    const int pubs = int((publishInfo >> 16) & 0xFF), names = int(publishInfo >> 24);
    const double trust = double(publishInfo & 0xFFFF) / 100.0;
    // spam heuristic: a single publisher whose /24 flooded the indexing node (trust < 0.1)
    if (publishInfo && pubs <= 1 && trust < 0.1) return;
    const QByteArray hash = e.answer.toHash();
    l.addAnswers();
    if (q.seen.contains(hash) || q.hits >= qMin(q.q.maxResults > 0 ? q.q.maxResults : 2000, m_cfg.maxSearchResults)) return;
    q.seen.insert(hash);
    ++q.hits;
    mx::SearchHit h;
    h.queryId = l.queryId;
    h.fileName = name;
    h.size = qint64(size);
    h.type = mediaTypeFromEd2k(type, name);
    h.durationSec = length > 0 ? length : -1;
    h.bitrateKbps = bitrate > 0 ? bitrate : -1;
    h.hashes.ed2k = hash;
    if (aichs.size() == 1 && pubs > 0 && pubs / aichs[0].first <= 3) h.hashes.aich = aichs[0].second;
    h.key = QStringLiteral("ed2k:") + toHex(hash);
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = formatEd2kFileLink(name, qint64(size), hash);
    s.connection = QStringLiteral("Kad");
    s.peers = avail;
    s.seeds = complete;
    if (publishInfo) {
        s.extra.insert(QStringLiteral("trust"), trust);
        s.extra.insert(QStringLiteral("publishers"), pubs);
        s.extra.insert(QStringLiteral("names"), names);
    }
    if (!codec.isEmpty()) s.extra.insert(QStringLiteral("codec"), codec);
    if (!artist.isEmpty()) s.extra.insert(QStringLiteral("artist"), artist);
    if (!album.isEmpty()) s.extra.insert(QStringLiteral("album"), album);
    if (!title.isEmpty()) s.extra.insert(QStringLiteral("title"), title);
    h.sources.append(s);
    emit searchHits(l.queryId, {h});
    if (q.hits >= qMin(q.q.maxResults > 0 ? q.q.maxResults : 2000, m_cfg.maxSearchResults))
        for (quint32 lid : std::as_const(q.lookups))
            for (Lookup *x : std::as_const(m_lookups)) if (x->id() == lid) x->prepareToStop(m_host->kadNowSecs());
}

void KadNode::processSourceResult(Lookup &l, const SearchResEntry &e)
{
    Download *d = nullptr;
    for (Download &x : m_downloads) if (x.lookupId == l.id()) d = &x;
    KadSource s;
    s.userHash = e.answer.toHash();
    quint32 hostIp = 0;
    for (const Tag &t : e.tags) {
        if (!t.name.isEmpty()) continue;
        switch (t.id) {
        case TAG_SOURCETYPE: if (t.isInt()) s.type = quint8(t.num); break;
        case TAG_SOURCEIP: if (t.isInt()) hostIp = quint32(t.num); break;
        case TAG_SOURCEPORT: if (t.isInt()) s.tcpPort = quint16(t.num); break;
        case TAG_SOURCEUPORT: if (t.isInt()) s.udpPort = quint16(t.num); break;
        case TAG_SERVERIP: if (t.isInt()) s.buddyIp = quint32(t.num); break;
        case TAG_SERVERPORT: if (t.isInt()) s.buddyPort = quint16(t.num); break;
        case TAG_BUDDYHASH:
            if (t.isStr()) { const QByteArray b = QByteArray::fromHex(t.str.toLatin1()); if (b.size() == 16) s.buddyId = b; }
            break;
        case TAG_ENCRYPTION: if (t.isInt()) s.cryptOptions = quint8(t.num); break;
        default: break;
        }
    }
    s.ip = hostIp ? kadIpToEd2k(hostIp) : 0;
    bool usable = false;
    switch (s.type) {
    case 1: case 4: usable = s.tcpPort && hostIp && isGoodKadIpPort(hostIp, s.tcpPort, m_cfg.allowLan); break;
    case 3: case 5:
        // firewalled with buddy: only useful if the source can connect to us
        usable = !firewalled() && s.tcpPort && s.buddyIp && s.buddyPort && s.buddyId.size() == 16;
        s.ip = 0;
        break;
    case 6: usable = !firewalled() && (s.cryptOptions & 0x08) && hostIp && s.udpPort && s.tcpPort; break;
    default: break;
    }
    // [share-ed2k] round 2 never ourselves: our user hash, or a record that names our Kad ID
    if (!usable || s.userHash == m_host->kadUserHash() || e.answer == m_id) return;
    l.addAnswers();
    if (!d || d->known.contains(s.userHash) || d->known.size() >= 2000) return;
    d->known.insert(s.userHash);
    emit sourcesFound(d->id, d->hash, {s});
}

// ---------------------------------------------------------------- searches API
bool KadNode::search(const mx::SearchQuery &q, QString *error)
{
    if (!m_running || contacts() == 0) { if (error) *error = MX_TR("Kad is not connected"); return false; }
    KadQueryPlan plan = planKadSearch(q);
    if (!plan.error.isEmpty()) { if (error) *error = plan.error; return false; }
    Query query;
    query.q = q;
    query.plan = plan;
    m_queries.insert(q.id, query);
    int started = 0;
    for (const KadLookupPlan &lp : std::as_const(plan.lookups)) {
        Lookup *l = startLookup(LookupType::Keyword, lp.target);
        if (!l) { m_pendingKeywordLookups.append({q.id, lp}); continue; }
        l->queryId = q.id;
        l->name = lp.keyword;
        l->searchTree = lp.tree;
        m_queries[q.id].lookups.insert(l->id());
        ++started;
    }
    QStringList kws;
    for (const KadLookupPlan &lp : std::as_const(plan.lookups)) kws << lp.keyword;
    emit logMessage(QStringLiteral("searching \"%1\" (keyword lookup%2 %3)").arg(userText(q.text), plan.lookups.size() > 1 ? QStringLiteral("s") : QString(),
                                                                                       userText(kws.join(QStringLiteral(", ")))));
    if (!started && m_pendingKeywordLookups.isEmpty()) { m_queries.remove(q.id); if (error) *error = MX_TR("no contacts"); return false; }
    return true;
}

void KadNode::cancelSearch(quint32 queryId)
{
    auto it = m_queries.find(queryId);
    if (it == m_queries.end()) return;
    for (quint32 lid : std::as_const(it->lookups))
        for (Lookup *l : std::as_const(m_lookups)) if (l->id() == lid) { l->queryId = 0; l->prepareToStop(m_host->kadNowSecs()); }
    for (int i = int(m_pendingKeywordLookups.size()) - 1; i >= 0; --i)
        if (m_pendingKeywordLookups[i].first == queryId) m_pendingKeywordLookups.removeAt(i);
    m_queries.erase(it);
}

// [search-1] the search's list is full: its keyword lookups ask no further node (the answers on their way still count,
// a stopping lookup waits 15 s for them) and the lookups not started yet are dropped
void KadNode::searchFull(quint32 queryId)
{
    auto it = m_queries.find(queryId);
    if (it == m_queries.end()) return;
    for (int i = int(m_pendingKeywordLookups.size()) - 1; i >= 0; --i)
        if (m_pendingKeywordLookups[i].first == queryId) m_pendingKeywordLookups.removeAt(i);
    for (quint32 lid : std::as_const(it->lookups))
        for (Lookup *l : std::as_const(m_lookups)) if (l->id() == lid) l->prepareToStop(m_host->kadNowSecs());
    if (it->lookups.isEmpty() && !it->done) {   // every lookup was still waiting for contacts
        it->done = true;
        m_queries.erase(it);
        QMetaObject::invokeMethod(this, [this, queryId] { emit searchDone(queryId); }, Qt::QueuedConnection);
    }
}

void KadNode::findSources(const QString &downloadId, const QByteArray &ed2kHash, qint64 size, const QString &name)
{
    if (ed2kHash.size() != 16 || size <= 0) return;
    auto it = m_downloads.find(downloadId);
    if (it == m_downloads.end()) {
        Download d;
        d.id = downloadId;
        d.hash = ed2kHash;
        d.size = size;
        d.name = name;
        d.nextSearch = 0;
        m_downloads.insert(downloadId, d);
    } else if (!name.isEmpty()) {
        it->name = name;
    }
}

void KadNode::stopFindSources(const QString &downloadId)
{
    auto it = m_downloads.find(downloadId);
    if (it == m_downloads.end()) return;
    for (Lookup *l : std::as_const(m_lookups)) if (l->id() == it->lookupId) l->prepareToStop(m_host->kadNowSecs());
    m_downloads.erase(it);
}

void KadNode::setSharedFiles(const QList<mx::SharedFile> &files)
{
    QHash<QByteArray, mx::SharedFile> shared;
    for (const mx::SharedFile &f : files)
        if (f.hashes.ed2k.size() == 16 && f.size > 0 && !f.name.isEmpty()) shared.insert(f.hashes.ed2k, f);
    m_shared = shared;
    // keyword index of our files (eMule CPublishKeywordList)
    QHash<KadId, PubKeyword> kw;
    for (auto it = m_shared.cbegin(); it != m_shared.cend(); ++it) {
        for (const QString &w : kadGetWords(it->name)) {
            const KadId t = kadKeywordHash(w);
            PubKeyword &k = kw[t];
            if (k.word.isEmpty()) {
                k.word = w;
                k.target = t;
            }
            if (k.files.size() < 1000) k.files.append(it.key());
        }
    }
    // [share-kad] the publish state is kept per file and per keyword (m_srcPub, m_kwPub, also across restarts): a new
    // list changes nothing of it. A keyword whose file list changed is looked at again at the next tick (next = 0);
    // before, every new list (one each 2 s while the library hashes) set the walk back to the first file in hash order
    for (auto it = kw.cbegin(); it != kw.cend(); ++it) {
        const auto old = m_keywords.constFind(it.key());
        if (old == m_keywords.cend() || old->files != it->files) {
            auto k = m_kwPub.find(it.key());
            if (k != m_kwPub.end() && k->next > m_host->kadNowSecs() + kKeywordFollowUp) k->next = 0;
        }
    }
    m_keywords = kw;
}

// ---------------------------------------------------------------- periodic
// [share-kad] one keyword and one source lookup may start each kPublishPaceSecs (eMule's pace), while fewer than
// kStoreKeyAtOnce / kStoreSrcAtOnce of that kind still store; each time the one that waited longest (never tried
// first, then the oldest try) among those due. A source is due when its entry is not alive (never stored, expired, or
// it names another way to reach us: a buddy change) or expires within kRepublishLead; a keyword when one of its files is
void KadNode::publishTick(qint64 now)
{
    if (!m_cfg.publish || !m_publishAllowed || !connected() || m_shared.isEmpty()) return;
    const bool gateOpen = !(firewalled() && !hasBuddy() && !directCallbackPossible());   // nobody could download from us
    if (gateOpen != m_lastGateOpen) {   // [share-kad] said once per change, not per tick
        m_lastGateOpen = gateOpen;
        emit logMessage(gateOpen ? QStringLiteral("publishing resumed: %1 of %2 files published").arg(QString::number(publishedFileCount()), QString::number(m_shared.size()))
                                 : QStringLiteral("publishing held: firewalled without a buddy, nobody could reach us (as eMule)"));
    }
    if (!gateOpen) return;
    const auto keywordTurn = [&]() -> bool {   // true: a store lookup started
        bool started = false;
        if (now >= m_nextPublishKey && runningStoreLookups(true) < kStoreKeyAtOnce && !m_keywords.isEmpty()) {
            m_nextPublishKey = now + kPublishPaceSecs;
            KadId best;
            qint64 bestTry = std::numeric_limits<qint64>::max();
            for (auto it = m_keywords.cbegin(); it != m_keywords.cend(); ++it) {
                KwPub &k = m_kwPub[it.key()];
                if (k.next > now || m_lookups.contains(it.key())) continue;
                if (kwDueFiles(it.key(), now, 1).isEmpty()) {
                    // nothing due: look again when the first alive file's entry comes into its lead time
                    qint64 first = std::numeric_limits<qint64>::max();
                    for (const QByteArray &f : it->files) {
                        const qint64 t = k.fileStoredAt.value(f);
                        if (t) first = qMin(first, t + KADEMLIAREPUBLISHTIMEK - kRepublishLead);
                    }
                    k.next = first == std::numeric_limits<qint64>::max() ? now + kRetryNoAnswer : qMax(first, now + 1);
                    continue;
                }
                if (k.lastTry < bestTry || (k.lastTry == bestTry && it.key() < best)) { bestTry = k.lastTry; best = it.key(); }
            }
            if (bestTry != std::numeric_limits<qint64>::max() && !storeStartFits(best)) {
                ++m_ctr.storeStartsHeld;   // the same keyword gets the next turn
            } else if (bestTry != std::numeric_limits<qint64>::max()) {
                if (Lookup *l = startLookup(LookupType::StoreKeyword, best)) {
                    started = true;
                    l->name = m_keywords.value(best).word;
                    for (const QByteArray &f : kwDueFiles(best, now, kKeywordFilesAlive)) l->fileIds.append(KadId::fromHash(f));
                    KwPub &k = m_kwPub[best];
                    k.lastTry = now;
                    k.next = now + KADEMLIAREPUBLISHTIMEK;   // set again when the lookup ends
                    StoreJob j;
                    j.started = now;
                    m_storeJobs.insert(l->id(), j);
                    m_pubDirty = true;
                }
            }
        }
        return started;
    };
    const auto sourceTurn = [&]() -> bool {   // true: a store lookup started
        bool started = false;
        if (now >= m_nextPublishSrc && runningStoreLookups(false) < (m_fastPace ? kStoreSrcAtOnceFast : kStoreSrcAtOnce)) {
            QByteArray best;
            qint64 bestTry = std::numeric_limits<qint64>::max();
            qint64 dueCount = 0;   // [kad-616] r5 the files whose entry is due (being stored now included)
            for (auto it = m_shared.cbegin(); it != m_shared.cend(); ++it) {
                const SrcPub s = m_srcPub.value(it.key());
                const bool due = srcAlive(s, now) ? now >= s.next : now >= s.retryAt;
                if (!due) continue;
                ++dueCount;
                if (m_lookups.contains(KadId::fromHash(it.key()))) continue;
                if (s.lastTry < bestTry || (s.lastTry == bestTry && it.key() < best)) { bestTry = s.lastTry; best = it.key(); }
            }
            const qint64 all = m_shared.size();
            if (!m_fastPace && m_cfg.fastPublishPace && dueCount && (dueCount * 4 >= all || dueCount >= kFastPaceDue)) {
                m_fastPace = true;
                ++m_ctr.fastPaceRuns;
            } else if (m_fastPace && ((dueCount * 10 < all && dueCount < kFastPaceEndDue) || !m_cfg.fastPublishPace)) {
                m_fastPace = false;
            }
            m_nextPublishSrc = now + (m_fastPace ? kFastPaceSecs : kPublishPaceSecs);
            if (!best.isEmpty() && !storeStartFits(KadId::fromHash(best))) {
                ++m_ctr.storeStartsHeld;
                // r5 the nodes' budget, not the pace, holds the stores back: the next try at the old pace, so the faster
                // one takes no turns from the keywords that share that budget (storeLookupsKeepNodesUnderTheirLimit: 4
                // nodes, the keywords got fewer than half their stores in 30 minutes when every second was a try)
                m_nextPublishSrc = now + kPublishPaceSecs;
            } else if (!best.isEmpty()) {
                if (Lookup *l = startLookup(LookupType::StoreFile, KadId::fromHash(best))) {
                    started = true;
                    l->name = m_shared.value(best).name;
                    m_srcPub[best].lastTry = now;
                    StoreJob j;
                    j.file = best;
                    j.started = now;
                    j.reach = currentReach();
                    m_storeJobs.insert(l->id(), j);
                    m_pubDirty = true;
                }
            }
        }
        return started;
    };
    // [share-kad] the two kinds share the nodes' request budget (a small routing table has room for a few lookups a
    // minute): the kind that did not start last goes first. Not an alternation per turn: the budget frees 60 s after a
    // send, 30 turns later, so every freed turn would fall to the same kind
    bool src = false, key = false;
    if (m_sourceFirst) { src = sourceTurn(); key = keywordTurn(); }
    else { key = keywordTurn(); src = sourceTurn(); }
    if (src != key) m_sourceFirst = key;
}

// [share-kad] the nodes a store lookup for `target` asks first (as startLookup and Lookup::start pick them), and the next
// ALPHA_QUERY behind them (asked when the first do not answer, and in a small table all there is): each can take
// kStoreReqPerNode more KADEMLIA2_REQ this minute with kStoreReqHeadroom to spare
bool KadNode::storeStartFits(const KadId &target) const
{
    QList<KadPeer> first = m_routing->closest(target, 3, 2 * ALPHA_QUERY, true);
    if (first.isEmpty()) first = m_routing->closest(target, 3, 2 * ALPHA_QUERY, false);
    for (const KadPeer &p : std::as_const(first))
        if (!outAllowed(p.ip, KADEMLIA2_REQ, kStoreReqPerNode + kStoreReqHeadroom)) return false;
    return true;
}

// [share-kad] every 30 min, when something happened: where publishing stands, in numbers (the per-lookup lines are
// debug lines)
void KadNode::publishSummaryTick(qint64 now)
{
    if (now < m_nextSummary) return;
    m_nextSummary = now + 1800;
    const KadCounters &c = m_ctr, &m = m_summaryMark;
    const quint64 stores = c.storesDone - m.storesDone;
    if (!stores && c.buddyRequests == m.buddyRequests && c.callbacksTaken == m.callbacksTaken && c.callbacksRelayed == m.callbacksRelayed) return;
    int due = 0;
    for (auto it = m_shared.cbegin(); it != m_shared.cend(); ++it) {
        const SrcPub s = m_srcPub.value(it.key());
        if (!srcAlive(s, now)) ++due;
    }
    emit logMessage(QStringLiteral("publishing: %1 of %2 files and %3 of %4 keywords published, %5 waiting; last 30 min: %6 stores "
                                   "(%7 unanswered, %8 node answers), %9 keyword files deferred, %10 store requests of others refused")
                        .arg(QString::number(publishedFileCount()), QString::number(m_shared.size()), QString::number(storedKeywordCount()),
                             QString::number(m_keywords.size()), QString::number(due), QString::number(stores),
                             QString::number(c.storesUnanswered - m.storesUnanswered), QString::number(c.storeNodes - m.storeNodes),
                             QString::number(c.keywordFilesDeferred - m.keywordFilesDeferred))
                        .arg(c.publishRefused - m.publishRefused));
    m_summaryMark = m_ctr;
}

// [share-kad] the buddy search (eMule: Kademlia.cpp / ClientList.cpp Process). Needed when connected and firewalled
// for TCP and UDP without a buddy. Offers wait in m_buddyOffers and are tried one after the other
void KadNode::buddyTick(qint64 now)
{
    const qint64 nowMs = m_host->kadNowMs();
    while (!m_buddyReqTimes.isEmpty() && nowMs - m_buddyReqTimes.first() >= 3600 * 1000) m_buddyReqTimes.removeFirst();
    if (m_buddyAsked.size() > 200) {
        for (auto it = m_buddyAsked.begin(); it != m_buddyAsked.end();) {
            if (nowMs - it.value() >= kBuddyAskSameNodeSecs * 1000) it = m_buddyAsked.erase(it); else ++it;
        }
    }
    if (m_buddyConnectPending && now - m_buddyConnectSince > kBuddyConnectTimeout)
        buddyConnectFailed(m_buddyConnectIp, QStringLiteral("no result after %1 s").arg(kBuddyConnectTimeout));
    if (!(m_cfg.buddies && connected() && firewalled() && udpFirewalled() && !hasBuddy())) return;
    if (m_buddyConnectPending) return;
    if (!m_buddyOffers.isEmpty()) { tryNextBuddyOffer(now); return; }
    if (now < m_nextFindBuddy) return;
    for (const Lookup *l : std::as_const(m_lookups)) if (l->type() == LookupType::FindBuddy) return;
    if (buddyRequestsLastHour(nowMs) + kBuddyRequestsPerSearch > kBuddyRequestsPerHour) {
        m_nextFindBuddy = now + 60;   // the hour's requests are used: when room comes
        return;
    }
    // the first search of a series is eMule's, around our ID inverted; after one without a buddy another region
    const KadId target = m_buddySeries == 0 ? buddyId() : nextBuddyTarget();
    if (!startLookup(LookupType::FindBuddy, target)) { m_nextFindBuddy = now + 10; return; }
    ++m_buddySeries;
    ++m_ctr.buddySearches;
    m_lastBuddyTarget = target;
    m_buddyRegions.insert(quint8(target.chunk(0) >> 24));
    m_nextFindBuddy = now + kBuddySearchEvery;
    if (m_buddySeries == 1)
        emit logMessage(QStringLiteral("firewalled, looking for a buddy (search 1, near our ID inverted, as eMule)"));
    else
        emit logMessage(QStringLiteral("firewalled, looking for a buddy (search %1, in another region: %2...)")
                            .arg(QString::number(m_buddySeries), target.toHex().left(8)));
}

// a region (the first 8 bits: the search tolerance) not asked in this series, where a node of our table lives (so the
// lookup has someone to reach); none left: any region not asked; all asked: start over
KadId KadNode::nextBuddyTarget()
{
    const quint8 own = quint8(buddyId().chunk(0) >> 24);
    if (m_buddyRegions.size() >= 256) m_buddyRegions.clear();
    QList<KadId> candidates;
    QSet<quint8> seen;
    if (m_routing)
        for (const Contact *c : m_routing->all()) {
            const quint8 r = quint8(c->id.chunk(0) >> 24);
            if (r == own || m_buddyRegions.contains(r) || seen.contains(r)) continue;
            seen.insert(r);
            candidates.append(c->id);
        }
    if (!candidates.isEmpty())
        return KadId::randomWithPrefix(candidates[int(QRandomGenerator::global()->bounded(int(candidates.size())))], 8);
    for (int tries = 0; tries < 1024; ++tries) {
        const KadId t = KadId::random();
        const quint8 r = quint8(t.chunk(0) >> 24);
        if (r != own && !m_buddyRegions.contains(r)) return t;
    }
    return KadId::random();
}

int KadNode::buddyRequestsLastHour(qint64 nowMs) const
{
    int n = 0;
    for (qint64 t : m_buddyReqTimes) if (nowMs - t < 3600 * 1000) ++n;
    return n;
}

void KadNode::sourceSearchTick(qint64 now)
{
    if (!connected() || now < m_nextSourceSearch) return;
    int running = 0;
    for (Lookup *l : std::as_const(m_lookups)) if (l->type() == LookupType::File) ++running;
    if (running >= KADEMLIATOTALFILE) return;
    for (Download &d : m_downloads) {
        if (d.lookupId || d.nextSearch > now) continue;
        Lookup *l = startLookup(LookupType::File, KadId::fromHash(d.hash));
        if (!l) { d.nextSearch = now + 60; continue; }
        l->downloadId = d.id;
        l->fileSize = d.size;
        l->name = d.name;
        d.lookupId = l->id();
        d.nextSearch = now + KADEMLIAREASKTIME;
        m_nextSourceSearch = now + 1;
        emit logMessage(QStringLiteral("looking for sources of %1").arg(d.name.isEmpty() ? toHex(d.hash) : userText(d.name))
);
        break;
    }
}

void KadNode::firewallTick(qint64 now)
{
    if (!m_cfg.firewallChecks) return;
    if (now >= m_nextFirewallCheck) {
        m_nextFirewallCheck = now + 3600;
        if (m_fwAcks >= 2 || m_recheckIp >= KADEMLIAFIREWALLCHECKS) m_fwHadVerdict = true;   // [diag-1]
        m_lastFirewallState = (m_fwAcks < 2);
        m_fwAcks = 0;
        m_recheckIp = 0;
        m_fwAsked.clear();
        m_fwAnswers.clear();
        // UDP recheck
        // [kad-4] what the diagnostics say while the new test runs: the last verdict (a test with none keeps the one
        // before). A timed-out test is not carried into m_udpLastState, as in eMule and aMule (ReCheckFirewallUDP)
        if (m_udpChecksFinished >= UDP_FIREWALLTEST_CLIENTSTOASK)
            m_udpLastVerdict = m_udpFirewalled ? FirewallInfo::Udp::Firewalled : FirewallInfo::Udp::Open;
        else if (m_udpTimedOut)
            m_udpLastVerdict = FirewallInfo::Udp::TimedOut;
        m_udpLastState = m_udpFirewalled;
        m_udpChecksRunning = m_udpChecksFinished = 0;
        m_udpTimedOut = false;
        m_udpTestNeedsLookup = true;
        m_udpTestStart = 0;   // [iss-17] a new test: its clock starts with its first lookup
        m_externAskIps.clear();
        m_externPorts.clear();
        m_nextFindBuddy = qMax(m_nextFindBuddy, now + 5 * 60);
    }
    for (auto it = m_fwAsked.begin(); it != m_fwAsked.end();) {
        if (it.value() >= 0 && m_host->kadNowMs() - it.value() > 10 * 60 * 1000) it = m_fwAsked.erase(it); else ++it;
    }
    const bool udpRunning = m_udpChecksFinished < UDP_FIREWALLTEST_CLIENTSTOASK;
    if (udpRunning && connected()) {
        if (m_udpTestNeedsLookup) {
            m_udpTestNeedsLookup = false;
            // [iss-17] once per test (start, recheck): a later lookup of the same test, after one whose candidates ran
            // out with no check answered, must not move it, or the 6 minute timeout below never comes (aMule sets it
            // in ReCheckFirewallUDP / Connected only, UDPFirewallTester.cpp)
            if (!m_udpTestStart) m_udpTestStart = now;
            if (startLookup(LookupType::NodeFwCheckUdp, KadId::random())) ++m_ctr.udpTestLookups;
            else m_udpTestNeedsLookup = true;   // [kad-3] not started (no contact to ask yet): the next tick tries again
        }
        if (!m_udpTimedOut && !m_udpFirewalled && firewalled() && m_udpTestStart && now - m_udpTestStart > 6 * 60 && !m_udpVerified) {
            m_udpTimedOut = true;
            emit logMessage(QStringLiteral("UDP firewall test timed out, assuming UDP firewalled"));
            emit statusChanged();
        }
        if (m_externAskIps.size() < EXTERNAL_PORT_ASKIPS && now >= m_nextExternPortLookup) {
            m_nextExternPortLookup = now + 15;
            if (const Contact *c = m_routing->randomContact(3, KADEMLIA_VERSION6_49aBETA))
                sendKad(c->ip, c->udpPort, KADEMLIA2_PING, QByteArray(), &c->id, c->keyFor(ourEd2kIp()), true);
        }
        udpFwQueryNext();
    }
}

void KadNode::tick()
{
    if (!m_running) return;
    const qint64 now = m_host->kadNowSecs();
    const qint64 nowMs = m_host->kadNowMs();
    const bool wasConnected = connected();
    // bootstrap while not connected
    if (!connected() && !m_bootstrap.isEmpty() && now >= m_nextBootstrap) {
        const BootNode b = m_bootstrap.takeFirst();
        m_nextBootstrap = now + (contacts() == 0 ? 2 : 15);
        sendKad(b.ip, b.port, KADEMLIA2_BOOTSTRAP_REQ, QByteArray(), (b.version >= KADEMLIA_VERSION6_49aBETA && !b.id.isZero()) ? &b.id : nullptr, 0, true);
    }
    // routing table timers (HELLO probes, random lookups)
    const bool longNoContact = m_lastContact && (now - m_lastContact) > (KADEMLIADISCONNECTDELAY - 5 * 60);
    m_routing->onTimers(now, longNoContact,
        [this](const Contact &c) {
            sendMyDetails(KADEMLIA2_HELLO_REQ, c.ip, c.udpPort, c.version, SenderKey{c.udpKey, c.udpKeyIp},
                          c.version >= KADEMLIA_VERSION6_49aBETA ? &c.id : nullptr, false);
        },
        [this](const KadId &t) { startLookup(LookupType::Node, t); });
    // [kad-2] a sparse table: the self and the random lookups below come often while they find new contacts, then
    // less and less (doubling) in a network that has no more to give (3 nodes, a LAN): aMule allows 10 KADEMLIA2_REQ
    // per minute from one address (PacketTracking.cpp). A new contact, from anywhere, brings them back
    const quint64 added = m_routing->addedTotal();
    const bool isConnected = connected();
    if (isConnected && !m_sparseWasConnected) m_sparseReset = true;   // connected again (after 20 min without contact)
    m_sparseWasConnected = isConnected;
    if (m_sparseReset) {   // as a new contact
        m_sparseReset = false;
        ++m_ctr.sparseResets;
        m_selfAddedMark = m_sparseAddedMark = ~added;
    }
    if (contacts() < 30 && added != m_selfAddedMark) m_nextSelfLookup = qMin(m_nextSelfLookup, now + 60);
    if (contacts() < 30 && added != m_sparseAddedMark) m_nextSparseLookup = qMin(m_nextSparseLookup, now + 10);
    if (now >= m_nextSelfLookup && contacts() > 0) {
        if (startLookup(LookupType::NodeComplete, m_id)) {
            if (contacts() < 30) {
                m_selfEvery = added != m_selfAddedMark ? 60 : qMin<qint64>(m_selfEvery * 2, 4 * 3600);
                m_selfAddedMark = added;
                m_nextSelfLookup = now + m_selfEvery;
            } else {
                m_nextSelfLookup = now + 4 * 3600;
            }
        } else {
            m_nextSelfLookup = now + 10;
        }
    }
    // sparse table (fresh network, LAN, just bootstrapped): a random lookup every 10 s; the zone
    // big timers alone would do only one per zone and hour
    if (contacts() > 0 && contacts() < 30 && now >= m_nextSparseLookup) {
        m_sparseEvery = added != m_sparseAddedMark ? 10 : qMin<qint64>(m_sparseEvery * 2, 3600);
        m_sparseAddedMark = added;
        m_nextSparseLookup = now + m_sparseEvery;
        startLookup(LookupType::Node, KadId::random());
    }
    // lookups
    const QList<KadId> targets = m_lookups.keys();
    for (const KadId &t : targets) {
        Lookup *l = m_lookups.value(t);
        if (!l) continue;
        if (l->maintain(this, now) == 2) {
            if (l->requestsSent() > 0 && !l->answered()) ++m_lookupsUnanswered;   // [kad-2]
            m_lookups.remove(t);
            lookupFinished(l);
            traceEnd(*l);   // [maps-1]
            delete l;
        }
    }
    // pending keyword lookups (target was busy)
    for (int i = 0; i < m_pendingKeywordLookups.size();) {
        const auto pl = m_pendingKeywordLookups[i];
        auto qit = m_queries.find(pl.first);
        if (qit == m_queries.end()) { m_pendingKeywordLookups.removeAt(i); continue; }
        if (m_lookups.contains(pl.second.target)) { ++i; continue; }
        Lookup *l = startLookup(LookupType::Keyword, pl.second.target);
        m_pendingKeywordLookups.removeAt(i);
        if (!l) {
            if (qit->lookups.isEmpty()) { const quint32 id = qit.key(); m_queries.erase(qit); emit searchDone(id); }
            continue;
        }
        l->queryId = pl.first;
        l->name = pl.second.keyword;
        l->searchTree = pl.second.tree;
        qit->lookups.insert(l->id());
    }
    firewallTick(now);
    buddyTick(now);   // [share-kad] buddy search when we are firewalled on both TCP and UDP
    sourceSearchTick(now);
    publishTick(now);
    publishSummaryTick(now);
    m_index.clean(now);
    // housekeeping
    if (nowMs - m_lastInCleanup > 12 * 60 * 1000) {
        m_lastInCleanup = nowMs;
        for (auto it = m_inTrack.begin(); it != m_inTrack.end();) {
            if (nowMs - it->firstMs > 10 * 60 * 1000) it = m_inTrack.erase(it); else ++it;
        }
        for (auto it = m_banned.begin(); it != m_banned.end();) {
            if (it.value() < nowMs) it = m_banned.erase(it); else ++it;
        }
        if (m_contactedIps.size() > 50000) m_contactedIps.clear();
    }
    if (nowMs - m_lastOutCleanup > 60 * 1000) {
        m_lastOutCleanup = nowMs;
        for (auto it = m_outTrack.begin(); it != m_outTrack.end();) {
            while (!it->isEmpty() && nowMs - it->first() > 180000) it->removeFirst();
            if (it->isEmpty()) it = m_outTrack.erase(it); else ++it;
        }
        for (auto it = m_floodOut.begin(); it != m_floodOut.end();) {   // [share-kad]
            while (!it->isEmpty() && nowMs - it->first() > 61000) it->removeFirst();
            if (it->isEmpty()) it = m_floodOut.erase(it); else ++it;
        }
    }
    if (now >= m_nextSave) {
        m_nextSave = now + 600;
        saveNodesDat();
        savePrefs();
        if (m_pubDirty) savePublishState();   // [share-kad]
    }
    if (wasConnected != connected()) emit statusChanged();
}

} // namespace mx::ed2k::kad

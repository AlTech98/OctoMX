// SPDX-License-Identifier: GPL-3.0-or-later
// KadNode: one Kad2 node: identity (KadID, UDP verify base key), routing table, packet
// processing for every Kad2 opcode, flood protection and request tracking, iterative lookups,
// keyword / source searches, publishing of our shared files, TCP/UDP firewall checks, external
// port detection, buddies, a small storing index and nodes.dat persistence.
//
// The node owns no sockets and no timers. Everything outside (UDP send, TCP connections for
// firewall checks / buddies, clock, logging) goes through KadHost, and the owner calls tick() once
// per second. That keeps the node testable with a simulated network and a virtual clock.
#pragma once

#include "mx/typed_text.h"
#include "kad_index.h"
#include "kad_routing.h"
#include "kad_search.h"

#include "mx/network_map.h"

#include "mx/types.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QSet>
#include <memory>

namespace mx::ed2k::kad {

struct KadConfig {
    QString dataDir;                 // nodes.dat, preferencesKad.dat, kad.json (empty = no persistence)
    bool allowLan = false;           // accept private / loopback contacts (LAN mode, tests)
    bool allowSameIp = false;        // test switch: several contacts per IP
    bool storeIndex = true;          // store what others publish to us (bounded index)
    bool firewallChecks = true;      // TCP firewall check, UDP firewall test, external port lookup
    bool forceTcpFirewalled = false; // tests: never consider ourselves TCP-open
    bool forceUdpFirewalled = false; // tests: behave as UDP firewalled (needs a buddy)
    int warmStartHellos = 10;        // HELLO_REQ to this many known contacts right after start
    int findBuddyDelaySecs = 300;    // first buddy search after start (eMule: 5 min)
    quint32 searchTolerance = SEARCHTOLERANCE;   // simulations of small networks widen this
    bool buddies = true;
    bool publish = true;
    bool fastStart = true;           // self lookup 5 s after start (eMule: 3 min)
    bool fastPublishPace = true;     // [kad-616] r5 source stores at 1 a second (40 at once) while many are due (tests: off)
    int maxPacketsPerSec = 80;       // outgoing Kad datagrams (token bucket, burst 2 s)
    int maxSearchResults = 2000;
    KadIndexLimits index;
};

struct KadSource {                   // a file source from KADEMLIA2_SEARCH_RES
    quint8 type = 0;                 // 1/4 HighID, 3/5 firewalled with buddy, 6 direct UDP callback
    QByteArray userHash;             // 16 bytes
    quint32 ip = 0;                  // eD2k order (0 for buddy sources)
    quint16 tcpPort = 0, udpPort = 0;
    quint32 buddyIp = 0;             // eD2k order
    quint16 buddyPort = 0;
    QByteArray buddyId;              // 16 wire bytes
    quint8 cryptOptions = 0;         // 0x01 supports, 0x02 requests, 0x04 requires, 0x08 direct callback
};

struct KadCounters {
    quint64 packetsIn = 0, packetsOut = 0, bytesIn = 0, bytesOut = 0;
    quint64 obfuscatedIn = 0, plainIn = 0, obfuscatedOut = 0;
    quint64 droppedFlood = 0, droppedUnsolicited = 0, droppedMalformed = 0, droppedRate = 0;
    quint64 answeredHello = 0, answeredReq = 0, answeredBootstrap = 0, answeredPing = 0, answeredSearch = 0;
    quint64 answeredPublish = 0, answeredFirewall = 0, answeredBuddy = 0, answeredOther = 0;
    quint64 keywordPublishes = 0, sourcePublishes = 0;   // PUBLISH_RES received for our publishes
    quint64 keywordsPublished = 0, filesPublished = 0;   // keyword / file lookups that got ≥ 1 PUBLISH_RES
    quint64 buddyRequests = 0, buddyOffers = 0;          // FINDBUDDY_REQ sent / FINDBUDDY_RES received
    quint64 lookups = 0;                                 // [kad-2] lookups started (every kind)
    quint64 udpTestLookups = 0;                          // [kad-3] lookups for UDP firewall testers started
    quint64 sparseResets = 0;                            // [kad-2] the sparse lookups back to 10 s / 60 s, not by a new contact
    // [share-kad] buddy: searches started (each asks up to 11 nodes: buddyRequests), connects that failed at any stage,
    // buddies found and lost
    quint64 buddySearches = 0, buddyConnectFailures = 0, buddiesFound = 0, buddiesLost = 0;
    // [share-kad] callbacks: relayed for the firewalled node we serve; from our buddy: taken, dropped, and the result of
    // the connection we then made
    quint64 callbacksRelayed = 0, callbacksTaken = 0, callbacksDropped = 0, callbackConnects = 0, callbackConnectFailures = 0;
    // [share-kad] our store lookups that ended, those no node answered, the distinct nodes that answered (sum), files a
    // keyword lookup could not carry (packet limits: they follow in the next one); store requests of others we refused
    quint64 storesDone = 0, storesUnanswered = 0, storeNodes = 0, keywordFilesDeferred = 0, publishRefused = 0;
    quint64 droppedFloodPublish = 0;   // [share-kad] of droppedFlood: PUBLISH_KEY_REQ / PUBLISH_SOURCE_REQ over the limit
    quint64 storeStartsHeld = 0;       // [share-kad] store lookup turns that waited: their first nodes were at their KADEMLIA2_REQ limit
    quint64 fastPaceRuns = 0;          // [kad-616] r5 times the faster source pace began (publishTick)
    quint64 storeRequestsHeld = 0;     // [kad-616] r5 KADEMLIA2_REQ of store lookups not sent: the node was at its limit
};

// [share-kad] where one shared file stands on Kad, as far as this node knows: the source entry (how to reach us, kept
// 5 hours by the nodes that stored it) and the keyword entries (the file's words, kept 24 hours). The plugin hands it
// out per file; times are wall clock seconds, 0 = never / not known.
struct KadPublishState {
    enum class Reason : quint8 {
        None,               // published: a source entry is alive
        PublishingOff,      // the setting kad/publish is off
        NotConnected,       // Kad is not running or not connected
        SelfLookupPending,  // the first lookup of our own ID has not ended (eMule publishes nothing before)
        FirewalledNoBuddy,  // firewalled, no buddy and no direct callback: nobody could reach us (eMule: nothing published)
        BuddyLost,          // as above, and the last entry named a buddy that is gone
        WaitingForTurn,     // allowed, not alive now: queued for its store lookup
        Publishing,         // its store lookup runs now
        NoHashOrName,       // no ed2k hash, size 0 or no name: not a Kad file
        NotShared           // not in the list the node publishes
    };
    enum class Via : quint8 { None, Open, DirectCallback, Buddy };
    bool published = false;          // a source entry is alive: stored, not expired, and it still says how to reach us
    qint64 storedAt = 0;             // the last store of the source that a node answered (first answer)
    int nodes = 0;                   // distinct nodes (by address) that answered that store
    Via via = Via::None;             // what that entry says: open, direct UDP callback, or through a buddy
    qint64 expiresAt = 0;            // storedAt + 5 h
    qint64 dueAt = 0;                // when the source is stored again (0: as soon as it is allowed and its turn comes)
    int keywords = 0;                // the file's keywords
    int keywordsAlive = 0;           // of them, stored with this file and not expired
    qint64 keywordsStoredAt = 0;     // the oldest store among the alive ones
    qint64 keywordsExpireAt = 0;     // the first of them to expire
    Reason reason = Reason::NotShared;
};

class KadHost {
public:
    virtual ~KadHost() = default;
    virtual qint64 kadNowMs() const = 0;     // monotonic
    virtual qint64 kadNowSecs() const = 0;   // wall clock seconds (contact ages, persistence)
    virtual void kadSendDatagram(quint32 ed2kIp, quint16 port, const QByteArray &bytes) = 0;
    virtual QByteArray kadUserHash() const = 0;
    virtual quint16 kadTcpPort() const = 0;
    virtual quint16 kadUdpPort() const = 0;          // our (internal) UDP port
    virtual quint8 kadCryptOptions() const = 0;      // 0x01/0x02/0x04 of our TCP obfuscation settings
    virtual quint32 kadPublicIp() const { return 0; } // eD2k order, from servers etc. (0 = unknown)
    virtual void kadLog(const QString &text) { Q_UNUSED(text) }
    // TCP side (all asynchronous; return false if impossible right now)
    virtual bool kadTcpFirewallCheck(quint32 ed2kIp, quint16 tcpPort, const QByteArray &userHash, quint8 cryptOptions)
    { Q_UNUSED(ed2kIp) Q_UNUSED(tcpPort) Q_UNUSED(userHash) Q_UNUSED(cryptOptions) return false; }
    virtual bool kadUdpFirewallCheck(quint32 ed2kIp, quint16 tcpPort, quint16 internPort, quint16 externPort, quint32 senderKey)
    { Q_UNUSED(ed2kIp) Q_UNUSED(tcpPort) Q_UNUSED(internPort) Q_UNUSED(externPort) Q_UNUSED(senderKey) return false; }
    virtual bool kadRequestBuddy(quint32 ed2kIp, quint16 tcpPort, quint16 udpPort, const QByteArray &userHash, quint8 cryptOptions)
    { Q_UNUSED(ed2kIp) Q_UNUSED(tcpPort) Q_UNUSED(udpPort) Q_UNUSED(userHash) Q_UNUSED(cryptOptions) return false; }
    virtual bool kadIncomingBuddy(quint32 ed2kIp, quint16 tcpPort, const QByteArray &userHash)
    { Q_UNUSED(ed2kIp) Q_UNUSED(tcpPort) Q_UNUSED(userHash) return false; }
    // we are someone's buddy: forward a KADEMLIA_CALLBACK_REQ as OP_CALLBACK over the buddy connection
    virtual bool kadRelayCallback(const QByteArray &checkWire, const QByteArray &fileWire, quint32 requesterHostIp, quint16 requesterTcpPort)
    { Q_UNUSED(checkWire) Q_UNUSED(fileWire) Q_UNUSED(requesterHostIp) Q_UNUSED(requesterTcpPort) return false; }
    virtual bool kadHasServedBuddy() const { return false; }
    // [share-ed2k] 1c a file we serve though it is not in the shared list: one still downloading
    virtual bool kadServesFile(const QByteArray &ed2kHash) const { Q_UNUSED(ed2kHash) return false; }
};

class KadNode : public QObject, public LookupHost {
    Q_OBJECT
public:
    KadNode(KadHost *host, const KadConfig &cfg, QObject *parent = nullptr);
    ~KadNode() override;

    void start();
    void stop();                     // persists nodes.dat / preferences
    bool running() const { return m_running; }
    void tick();                     // once per second

    // ---- identity / state
    const KadId &id() const { return m_id; }
    quint32 udpBaseKey() const { return m_udpKey; }
    quint32 verifyKeyFor(quint32 ed2kIp) const { return udpVerifyKey(m_udpKey, ed2kIp); }
    int contacts() const { return m_routing ? m_routing->count() : 0; }
    bool connected() const;
    bool firewalled() const;          // TCP
    bool udpFirewalled() const;
    bool udpVerified() const { return m_udpVerified; }
    bool directCallbackPossible() const { return firewalled() && !udpFirewalled() && m_udpVerified; }
    quint32 kadIp() const { return m_kadIp; }          // host order, learned from FIREWALLED_RES
    quint16 externalPort() const { return m_externPort; }
    quint32 estimatedUsers() const;
    bool hasBuddy() const { return m_buddyIp != 0; }
    quint32 buddyIp() const { return m_buddyIp; }      // eD2k order
    quint16 buddyPort() const { return m_buddyPort; }
    KadId buddyId() const { return m_id ^ KadId::allOnes(); }
    // [kad-4] TAG_BUDDYHASH of our source entries: as eMule, the hex of the buddy ID's wire bytes (aMule reads it as
    // big-endian bytes: see checkCallback)
    QString buddyHashTag() const { return QString::fromLatin1(buddyId().toWire().toHex()); }
    quint8 connectOptions(bool withCallback) const;
    const KadCounters &counters() const { return m_ctr; }
    int runningLookups() const { return int(m_lookups.size()); }
    int bootstrapPending() const { return int(m_bootstrap.size()); }
    RoutingTable *routing() const { return m_routing.get(); }
    KadIndex &index() { return m_index; }
    const KadConfig &config() const { return m_cfg; }
    QString statusText() const;
    mx::TypedText statusTyped() const;   // [lang-1] review 3: the same, typed
    // [diag-1] Connection Test: the state of the TCP / UDP firewall checks
    struct FirewallInfo {
        int tcpAcks = 0;            // TCP connect-backs that arrived this round (2 = open)
        int tcpAnswers = 0;         // FIREWALLED_RES received this round
        int tcpNeeded = 0;          // answers needed for a verdict
        bool tcpChecked = false;    // a verdict exists (this round or the last one)
        bool udpVerified = false;   // a UDP firewall test packet arrived: UDP open
        bool udpTimedOut = false;
        int udpFinished = 0, udpNeeded = 0;
        // [kad-4] the UDP verdict to show: this test's, else (a new test runs: the hourly recheck, or the Connection
        // Test started it) the one before (udpVerdictIsOld). udpVerified is aMule's "a verdict exists", open or not.
        enum class Udp { None, Open, Firewalled, TimedOut } udpVerdict = Udp::None;
        bool udpVerdictIsOld = false;
        bool checksOn = true;
    };
    FirewallInfo firewallInfo() const;
    void recheckFirewall();         // start a new check round on the next tick

    // ---- datagrams (from the shared UDP socket)
    Deobfuscated deobfuscate(quint32 ed2kIp, const QByteArray &raw) const;
    // plain Kad datagram (0xE4/0xE5 first)
    void handleDatagram(quint32 ed2kIp, quint16 port, const QByteArray &plain, bool obfuscated, bool validReceiverKey,
                        quint32 senderVerifyKey);

    // ---- bootstrap
    void addBootstrapNode(quint32 hostIp, quint16 port, bool sendNow = true);
    int loadNodesDat(const QByteArray &data, const QString &origin);   // contacts added / queued
    void bootstrapFromPeer(quint32 ed2kIp, quint16 kadPort, quint8 kadVersion);   // eD2k hello with a Kad port
    QByteArray nodesDatSnapshot() const;
    bool saveNodesDat() const;

    // ---- searches
    bool search(const mx::SearchQuery &q, QString *error = nullptr);
    void cancelSearch(quint32 queryId);
    void searchFull(quint32 queryId);   // [search-1] NetworkPlugin::searchFull
    void findSources(const QString &downloadId, const QByteArray &ed2kHash, qint64 size, const QString &name);
    void stopFindSources(const QString &downloadId);
    void setSharedFiles(const QList<mx::SharedFile> &files);
    int publishedKeywordCount() const { return int(m_keywords.size()); }
    // [iss-11] shared files that nodes stored as sources in this session, of sharedFileCount(); and
    // whether publishing waits: firewalled, no buddy, no direct callback (eMule publishes nothing then)
    int publishedFileCount() const;
    bool filePublished(const QByteArray &ed2kHash) const;   // [iss-15] #41 counted by publishedFileCount()
    int storedKeywordCount() const;
    QString lookupSummary() const;
    int sharedFileCount() const { return int(m_shared.size()); }
    bool publishWaitsForBuddy() const { return firewalled() && !hasBuddy() && !directCallbackPossible(); }
    bool buddyWasLost() const { return m_buddyWasLost; }   // [kad-616] the last buddy went (none since; reset at stop)
    // [iss-11] L-c what is known: the firewall check has a verdict; a buddy search ended without a buddy
    bool firewallKnown() const;
    bool buddySearchFailed() const { return m_buddySearchFailed; }
    QList<mx::MemoryUse> memoryUse() const;   // [iss-11]
    // [share-kad] per file: published where, or why not (kad_node.h KadPublishState). [kad-616] keywords false: the
    // source entry only (no hash of each word: "Where Is This Shared?" counts a folder's files every 5 s while open)
    KadPublishState publishState(const mx::SharedFile &f, bool keywords = true) const;
    bool savePublishState();                  // kadpublish.dat in the data dir (also every 10 min and at stop)
    int buddyOffersWaiting() const { return int(m_buddyOffers.size()); }
    KadId lastBuddySearchTarget() const { return m_lastBuddyTarget; }
    int runningStoreLookups(bool keywords) const;   // not counting those that stopped and only wait to be removed
    bool fastPublishPace() const { return m_fastPace; }   // [kad-616] r5

    // ---- [maps-1] the map of the Kad tab (kad_map.cpp, mx/maps/kad_map.h)
    mx::NetworkMap networkMap() const;       // from memory; sends nothing
    void setMapWatched(bool on);             // the path of every lookup is recorded, not only of the user's searches
    void forgetMapRuns();                    // the user cleared the search history

    // ---- TCP-side events (via the host)
    // [kad-2] theirConnection: the ACK came on a connection the tester opened to us (only that one proves our port)
    void onTcpFirewallAck(quint32 ed2kIp, bool theirConnection);
    // a peer asked us (OP_FWCHECKUDPREQ) to test its UDP ports
    void answerUdpFirewallCheck(quint32 ed2kIp, quint16 internPort, quint16 externPort, quint32 senderKey, bool alreadyKnown);
    void onUdpFirewallCheckFailed(quint32 ed2kIp);
    void buddyConnected(quint32 ed2kIp, quint16 udpPort);
    void buddyLost();
    // [share-kad] the connection to an offered buddy failed (refused, not made, closed before the handshake): logged,
    // counted, and the next offer of the search is tried
    void buddyConnectFailed(quint32 ed2kIp, const QString &why);
    // [share-kad] callbacks, for the counters (the TCP side lives in the plugin)
    enum class CallbackEvent { Relayed, Taken, Dropped, Connected, ConnectFailed };
    void noteCallback(CallbackEvent e);
    // OP_CALLBACK from our buddy: is it for us and for a file we have?
    bool checkCallback(const QByteArray &checkWire, const QByteArray &fileWire) const;
    // download from a firewalled source: ask its buddy to make it connect to us
    bool sendCallbackRequest(quint32 buddyEd2kIp, quint16 buddyPort, const QByteArray &buddyIdWire, const QByteArray &fileHash);

    // LookupHost
    void lookupSendRequest(Lookup &l, const KadPeer &peer, quint8 count) override;
    void lookupReached(Lookup &l, const KadPeer &peer) override;
    bool lookupLanAllowed() const override { return m_cfg.allowLan; }
    quint32 lookupTolerance() const override { return m_cfg.searchTolerance; }

signals:
    void searchHits(quint32 queryId, const QList<mx::SearchHit> &hits);
    void searchDone(quint32 queryId);
    void sourcesFound(const QString &downloadId, const QByteArray &fileHash, const QList<mx::ed2k::kad::KadSource> &sources);
    void statusChanged();
    void logMessage(const QString &text);
    void debugMessage(const QString &text);   // [share-kad] one line per store lookup (debug level: thousands an hour)
    void incomingSearches(int count);   // [engine-3] keyword search requests we answered (SPM figure)

private:
    struct SenderKey { quint32 key = 0, ip = 0; };
    struct Ctx { quint32 ip; quint16 port; bool obfuscated; bool validKey; SenderKey sk; };

    // sending
    bool sendKad(quint32 hostIp, quint16 port, quint8 opcode, const QByteArray &payload, const KadId *targetId,
                 quint32 receiverKey, bool request);
    bool sendToPeer(const KadPeer &p, quint8 opcode, const QByteArray &payload, bool request);
    void sendMyDetails(quint8 opcode, quint32 ip, quint16 port, quint8 version, const SenderKey &sk, const KadId *targetId,
                       bool requestAck);
    void firewalledCheck(quint32 ip, quint16 port, const SenderKey &sk, quint8 version);
    quint32 keyValue(const SenderKey &sk) const;
    quint32 ourEd2kIp() const;

    // tracking
    void trackOut(quint32 ip, quint8 opcode);
    bool onOutTrackList(quint32 ip, quint8 opcode, bool remove = true);
    // [share-kad] may one more request of this kind go to this node now? Never more in 60 s than an eMule or aMule
    // receiver takes from one IP (PacketTracking.cpp): it drops the rest and bans at five times the number
    bool outAllowed(quint32 ip, quint8 opcode, int count = 1) const;
    bool storeStartFits(const KadId &target) const;   // [share-kad]
    bool inFloodAllowed(quint32 ip, quint8 opcode);
    bool takeToken();

    // handlers
    void process(const Ctx &c, quint8 opcode, const QByteArray &p);
    bool addContactFromHello(const Ctx &c, const HelloMsg &h, quint16 udpPort, bool fromHelloReq, bool *requestsAck);
    void onBootstrapReq(const Ctx &c);
    void onBootstrapRes(const Ctx &c, const QByteArray &p);
    void onHelloReq(const Ctx &c, const QByteArray &p);
    void onHelloRes(const Ctx &c, const QByteArray &p);
    void onHelloResAck(const Ctx &c, const QByteArray &p);
    void onReq(const Ctx &c, const QByteArray &p);
    void onRes(const Ctx &c, const QByteArray &p);
    void onSearchKeyReq(const Ctx &c, const QByteArray &p);
    void onSearchSourceReq(const Ctx &c, const QByteArray &p);
    void onSearchRes(const Ctx &c, const QByteArray &p);
    void onPublishKeyReq(const Ctx &c, const QByteArray &p);
    void onPublishSourceReq(const Ctx &c, const QByteArray &p);
    void onPublishRes(const Ctx &c, const QByteArray &p);
    void onFirewalledReq(const Ctx &c, const QByteArray &p, bool v2);
    void onFirewalledRes(const Ctx &c, const QByteArray &p);
    void onFindBuddyReq(const Ctx &c, const QByteArray &p);
    void onFindBuddyRes(const Ctx &c, const QByteArray &p);
    void onCallbackReq(const Ctx &c, const QByteArray &p);
    void onPing(const Ctx &c);
    void onPong(const Ctx &c, const QByteArray &p);
    void onFirewallUdp(const Ctx &c, const QByteArray &p);
    void sendSearchResults(const Ctx &c, const KadId &target, const QList<SearchResEntry> &results);

    // lookups
    Lookup *startLookup(LookupType type, const KadId &target);
    void lookupFinished(Lookup *l);
    void traceStart(Lookup *l);              // [maps-1] kad_map.cpp
    void traceEnd(const Lookup &l);
    void traceStop();
    void traceBuddyOffer(quint32 ip, quint16 port);
    mx::MapRun mapRun(const Lookup &l, qint64 ended) const;
    void processKeywordResult(Lookup &l, const KadPeer *from, const SearchResEntry &e);
    void processSourceResult(Lookup &l, const SearchResEntry &e);
    void publishTick(qint64 now);
    void sourceSearchTick(qint64 now);
    void firewallTick(qint64 now);
    void buddyTick(qint64 now);
    void udpFwQueryNext();
    TagList keywordTagsFor(const mx::SharedFile &f, quint8 targetVersion) const;

    // [share-kad] publishing state
    struct Reach { quint8 via = 0; quint32 ip = 0; quint16 port = 0; };   // via: KadPublishState::Via
    Reach currentReach() const;
    struct SrcPub {                   // per ed2k hash: the source entry
        qint64 storedAt = 0;          // first answer of the last store that got one
        quint16 nodes = 0;            // distinct nodes that answered it
        Reach reach;                  // what that entry says
        qint64 lastTry = 0;           // the last store lookup's start (order: the longest waiting first)
        qint64 next = 0;              // an alive entry is stored again at (before it expires)
        qint64 retryAt = 0;           // not alive: the last store got no answer, tried again at
    };
    struct KwPub {                    // per keyword target: the files stored under it
        QHash<QByteArray, qint64> fileStoredAt;   // ed2k hash -> first answer of the lookup that carried it
        qint64 lastTry = 0, next = 0;
        quint16 nodes = 0;            // distinct nodes that answered its last store
    };
    bool srcAlive(const SrcPub &s, qint64 now) const;
    bool kwFileAlive(const KwPub &k, const QByteArray &file, qint64 now) const;
    QList<QByteArray> kwDueFiles(const KadId &target, qint64 now, int max) const;
    struct StoreJob {                 // one running store lookup
        QByteArray file;              // StoreFile: ed2k hash
        QList<QByteArray> payloads[2];    // StoreKeyword: PUBLISH_KEY_REQ payloads (without, with AICH), built once
        QList<QByteArray> carried[2];     // the files those payloads carry
        bool built[2] = {false, false};
        QSet<quint32> asked, answered;    // node addresses (host order)
        QHash<quint32, int> askedCls;     // StoreKeyword: which payloads a node got
        int reached = 0;                  // nodes in reach (within the tolerance), asked or not (our flood limit)
        qint64 started = 0, firstAnswer = 0;
        Reach reach;
    };
    void buildKeywordPackets(Lookup &l, StoreJob &j, int cls);
    void storeFinished(Lookup &l, qint64 now);
    void loadPublishState();
    void publishSummaryTick(qint64 now);
    // [share-kad] buddy search
    KadId nextBuddyTarget();
    void tryNextBuddyOffer(qint64 now);
    int buddyRequestsLastHour(qint64 now) const;

    // persistence
    void loadPrefs();
    void savePrefs() const;
    void loadNodesFile();

    KadHost *m_host;
    KadConfig m_cfg;
    bool m_running = false;
    KadId m_id;
    quint32 m_udpKey = 0;
    std::unique_ptr<RoutingTable> m_routing;
    // [iss-7] estimatedUsers(): computed at most every kUsersCacheMs (every status call asked for it:
    // a walk over all zones with a pow() each, many times a second while transfers update the status)
    mutable quint32 m_usersCache = 0;
    mutable QElapsedTimer m_usersCacheAge;   // invalid = nothing computed yet
    KadIndex m_index;
    KadCounters m_ctr;

    // connection state
    qint64 m_lastContact = 0;        // s
    qint64 m_startedAt = 0;
    bool m_publishAllowed = false;
    qint64 m_nextSelfLookup = 0, m_nextFirewallCheck = 0, m_nextFindBuddy = 0, m_nextExternPortLookup = 0;
    qint64 m_nextSave = 0, m_nextBootstrap = 0, m_nextSparseLookup = 0, m_nextPublishKey = 0, m_nextPublishSrc = 0, m_nextSourceSearch = 0;
    // [kad-2] below 30 contacts: the intervals of the random and the self lookup, doubled while the table gains no
    // new contact (up to eMule's own timers: a zone's random lookup each hour, the self lookup each 4 hours)
    qint64 m_sparseEvery = 10, m_selfEvery = 60;
    quint64 m_sparseAddedMark = 0, m_selfAddedMark = 0;
    // back to the short intervals at the next tick: a KADEMLIA2_REQ from a node not in the table, connected again
    // (after a time without contact), a lookup answered after lookups that got no answer
    bool m_sparseReset = false;
    bool m_sparseWasConnected = false;
    int m_lookupsUnanswered = 0;        // lookups in a row that ended with requests sent and no answer
    quint32 m_kadIp = 0;             // host order
    // TCP firewall check
    int m_recheckIp = 0;             // FIREWALLED_RES received this round
    int m_fwAcks = 0;                // TCP ACKs received this round
    bool m_lastFirewallState = true;
    bool m_fwHadVerdict = false;     // [diag-1] a check round finished with a verdict
    bool m_buddySearchFailed = false;   // [iss-11] L-c a buddy search ended without one (since the last buddy)
    QHash<quint32, qint64> m_fwAsked;   // host ip -> ms (FIREWALLED(2)_REQ sent); -1 its ACK counted, -2 its ACK came
                                        // on a connection we opened ([kad-2]: the tester counts for nothing)
    QHash<quint32, int> m_fwAnswers;    // [kad-2] FIREWALLED_RES counted in m_recheckIp, per tester
    // UDP firewall test
    bool m_udpFirewalled = false, m_udpLastState = false, m_udpVerified = false, m_udpTimedOut = false;
    int m_udpChecksRunning = 0, m_udpChecksFinished = 0;
    FirewallInfo::Udp m_udpLastVerdict = FirewallInfo::Udp::None;   // [kad-4] the last test's, for the diagnostics
    qint64 m_udpTestStart = 0;
    bool m_udpTestNeedsLookup = true;
    QList<KadPeer> m_udpCandidates;
    QHash<quint32, bool> m_udpTesters;   // host ip -> answered
    QSet<quint32> m_contactedIps;        // host IPs we ever sent UDP to (bounded)
    // external port
    QList<quint32> m_externAskIps;
    QList<quint16> m_externPorts;
    quint16 m_externPort = 0;
    // buddy
    quint32 m_buddyIp = 0;           // eD2k order
    quint16 m_buddyPort = 0;
    // bootstrap
    struct BootNode { quint32 ip; quint16 port; KadId id; quint8 version; };
    QList<BootNode> m_bootstrap;
    qint64 m_lastPeerBootstrap = 0;
    // packet tracking
    QHash<quint64, QList<qint64>> m_outTrack;   // (ip << 8 | opcode) -> send times (ms)
    qint64 m_lastOutCleanup = 0;
    struct InTrack { int count = 0; qint64 firstMs = 0; };
    QHash<quint64, InTrack> m_inTrack;    // (ip << 8 | opcode) -> counter
    QHash<quint32, qint64> m_banned;      // host ip -> until ms
    QHash<quint64, QList<qint64>> m_floodOut;   // [share-kad] (ip << 8 | opcode) -> send times (ms) of the last 61 s
    qint64 m_lastInCleanup = 0;
    double m_tokens = 0;
    qint64 m_tokenMs = 0;

    // lookups
    QHash<KadId, Lookup *> m_lookups;
    quint32 m_nextLookupId = 1;
    bool m_mapWatched = false;                      // [maps-1]
    QList<mx::MapRun> m_mapUserRuns, m_mapOwnRuns;  // [maps-1] ended lookups, the newest first
    QHash<quint32, QSet<quint32>> m_searchAsked;   // lookup id -> host ips sent a search/publish request

    // keyword searches
    struct Query {
        mx::SearchQuery q;
        KadQueryPlan plan;
        QSet<quint32> lookups;            // lookup ids still running
        QSet<QByteArray> seen;            // ed2k hashes reported
        int hits = 0;
        bool done = false;
    };
    QHash<quint32, Query> m_queries;
    QList<QPair<quint32, KadLookupPlan>> m_pendingKeywordLookups;   // started when the target is free

    // source searches
    struct Download {
        QString id;
        QByteArray hash;
        qint64 size = 0;
        QString name;
        qint64 nextSearch = 0;            // s
        QSet<QByteArray> known;           // user hashes reported
        quint32 lookupId = 0;
    };
    QHash<QString, Download> m_downloads;

    // publishing
    struct PubKeyword { QString word; KadId target; QList<QByteArray> files; };
    QHash<KadId, PubKeyword> m_keywords;
    QHash<QByteArray, mx::SharedFile> m_shared;     // ed2k hash -> file
    // [share-kad] what nodes stored (kept across restarts in kadpublish.dat): per file its source entry, per keyword
    // the files stored under it. Replaces the session-only m_storedSources / m_storedKeywords / m_nextSrcPublish of
    // [iss-11]; an entry counts while it lives (5 h sources, 24 h keywords) and, for a source, while it still says how
    // to reach us (another buddy, our address or open / firewalled changed: not alive)
    QHash<QByteArray, SrcPub> m_srcPub;
    QHash<KadId, KwPub> m_kwPub;
    QHash<quint32, StoreJob> m_storeJobs;           // lookup id -> its store job
    bool m_pubDirty = false;
    qint64 m_nextPubSave = 0;
    bool m_lastGateOpen = true;                     // [share-kad] for the "publishing held / resumed" lines
    bool m_sourceFirst = false;                     // [share-kad] publishTick: the kind of store lookup that did not start last
    bool m_fastPace = false;                        // [kad-616] r5 publishTick: source stores at the faster pace
    qint64 m_nextSummary = 0;
    KadCounters m_summaryMark;                      // the counters at the last summary line
    // [share-kad] buddy search: the series since the last buddy (the first search at ~ID as eMule, then other
    // regions), the requests of the last hour, when each node was asked, the offers waiting for their turn
    int m_buddySeries = 0;
    QSet<quint8> m_buddyRegions;                    // first bytes of the targets asked in this series
    KadId m_lastBuddyTarget;
    QList<qint64> m_buddyReqTimes;                  // ms
    QHash<quint32, qint64> m_buddyAsked;            // host ip -> ms
    struct BuddyOffer { quint32 ed2kIp = 0; quint16 tcpPort = 0, udpPort = 0; QByteArray userHash; quint8 crypt = 0; qint64 at = 0; };
    QList<BuddyOffer> m_buddyOffers;
    bool m_buddyConnectPending = false;
    quint32 m_buddyConnectIp = 0;
    qint64 m_buddyConnectSince = 0;
    bool m_buddyWasLost = false;                    // the last buddy went (for KadPublishState::BuddyLost)
};

} // namespace mx::ed2k::kad

Q_DECLARE_METATYPE(mx::ed2k::kad::KadSource)

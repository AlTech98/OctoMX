// SPDX-License-Identifier: GPL-3.0-or-later
// Gnutella module: the plugin: leaf servent engine behind mx::NetworkPlugin.
//   gnut_plugin.cpp  lifecycle, settings, status, servers list, persistence
//   gnut_net.cpp     ultrapeer connections, bootstrap (GWC/UHC), message dispatch, QRP, vendor msgs
//   gnut_search.cpp  searches, query hits, source finding, downloads (RangeSource), browse
//   gnut_serve.cpp   listener (handshake / HTTP / GIV / connect-back), answering queries, uploads,
//                    upload slots + queue, PUSH handling, THEX cache, browse-host packets
#pragma once

#include "gnut_browse.h"
#include "gnut_connection.h"
#include "gnut_hostcache.h"
#include "gnut_map.h"   // [maps-1]
#include "gnut_qrp.h"
#include "gnut_source.h"
#include "gnut_trace.h"
#include "gnut_upload.h"
#include "gnutella_plugin.h"

#include "mx/upload_slots.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;
class QTcpServer;
class QTcpSocket;
class QUdpSocket;

namespace mx::gnut {

// Built-in bootstrap lists (each entry answered a live connection test on 2026-11-20).
QStringList defaultGwcs();
QStringList defaultUhcs();

class PushDial;   // [share-gnut] gnut_serve.cpp: one PUSH connect-back in flight

class GnutellaPlugin : public mx::NetworkPlugin, public ServeHost, public SourceHost {
    Q_OBJECT
public:
    explicit GnutellaPlugin(QObject *parent = nullptr);
    ~GnutellaPlugin() override;

    // ---- NetworkPlugin
    mx::Net net() const override { return mx::Net::Gnutella; }
    int capabilities() const override { return CanSearch | CanFindSources | CanFetchRanges | CanServe | CanBrowse; }
    void init(const mx::PluginContext &ctx) override;
    void start() override;
    void stop() override;
    mx::NetworkStatus status() const override;
    QList<mx::ServerEntry> servers() const override;
    void addServer(const QString &address, const QString &name) override;
    void removeServer(const QString &id) override;
    void connectServer(const QString &id) override;
    void disconnectServer(const QString &id) override;
    void search(const mx::SearchQuery &q) override;
    void cancelSearch(quint32 queryId) override;
    void searchFull(quint32 queryId) override;   // [search-1]
    void findSources(const QString &downloadId, const mx::FileHashes &h, qint64 size, const QString &name) override;
    void stopFindSources(const QString &downloadId) override;
    mx::RangeSource *openSource(const QString &downloadId, const mx::FileHashes &h, qint64 size,
                                const mx::SearchSource &src) override;
    void setSharedFiles(const QList<mx::SharedFile> &files) override;
    mx::PublishInfo publishInfo(const mx::SharedFile &f) const override;   // [share-gnut] from the traces
    void browse(quint32 requestId, const mx::UserRef &u) override;
    void cancelUpload(const QString &uploadId) override;
    bool startUploadNow(const QString &uploadId) override;              // [glue-3]
    bool setUploadPriority(const QString &uploadId, int priority) override;   // [glue-3]
    QStringList queuedUploadIds() const;                                 // [glue-3] queue order (tests)
    // [diag-1]
    mx::PluginDiagnostics diagnostics() const override;
    QList<mx::MemoryUse> memoryUse() const override;   // [iss-11]
    void recheckConnectivity() override;
    // [maps-1] gnut_map.cpp
    bool hasMap() const override { return true; }
    mx::NetworkMap networkMap() const override;
    QList<mx::MapCounter> mapCounters() const override;
    void forgetMapRuns() override { m_mapSearches.clear(); }

    // ---- introspection for tests / probe
    QVariantMap debugStats() const;
    QByteArray serventGuid() const { return m_guid; }
    // [share-gnut] round 2: is this servent ourselves? Our GUID, or one of our addresses (an address of this
    // computer, loopback, the external address the network told us) with our port or a port the router maps to it.
    // Such a servent is never a source, and its requests are not served.
    bool isSelf(const HostPort &a, const QByteArray &guid = QByteArray()) const override;
    void portMappingChanged(const mx::PortMapping &m) override;
    quint16 listenPort() const { return m_port; }
    QStringList connectionLines() const;
    int connectedCount() const;
    // [iss-6] the queries answered since the last summary line go to the log as one line a minute
    void logAnsweredSummary();
    // [share-gnut] tests: how long a PUSH connect-back may take (20 s in the program), and how many are in flight
    void setPushTimeoutMs(int ms) { m_pushTimeoutMs = ms; }
    int pushesInFlight() const { return int(m_pushDials.size()); }
    // [share-gnut] what happened to a shared file (by its SHA-1) in this session, and whether the search
    // table our ultrapeers hold has it (gnut_trace.h)
    FileTrace fileTrace(const QByteArray &sha1) const { return m_traces.value(sha1); }
    QrpReach qrpReach(const QByteArray &sha1) const;
    QList<QrpLink> qrpLinks() const;
    // [share-gnut] tests: shorter waits. Reachability ("not firewalled") holds while an incoming connection
    // proved it in the last reachableEvidenceMs; older evidence is checked again with connect-back requests,
    // and without one within connectBackWaitMs we are firewalled again. While firewalled the same check runs
    // every reachableEvidenceMs. An ultrapeer that did not acknowledge our push-proxy request is asked again
    // after proxyRetryMs.
    struct Timing {
        int reachableEvidenceMs = 30 * 60000;
        int connectBackWaitMs = 90000;
        int proxyRetryMs = 5 * 60000;
    } timing;

    // ---- ServeHost
    mx::LibraryAccess *library() override { return m_ctx.library; }
    mx::RateLimiter *limiter() override { return m_ctx.limiter; }
    UploadTurns *uploadTurns() override { return &m_uploadTurns; }   // [slots-615]
    QString userAgent() const override { return m_userAgent; }
    bool sharedBySha1(const QByteArray &sha1, mx::SharedFile *out) override;
    bool sharedByTth(const QByteArray &tth, mx::SharedFile *out) override;
    bool sharedByIndex(quint32 index, mx::SharedFile *out) override;
    quint32 indexOf(const mx::SharedFile &f) override;
    int acquireSlot(UploadSession *s, const QString &key, const QString &parqId, QueueInfo *q) override;
    void releaseSlot(UploadSession *s) override;
    bool browseAllowed(const HostPort &peer) override;
    QList<QByteArray> browsePackets() override;
    QByteArray thexFor(const mx::SharedFile &f, int *retryAfter) override;
    QByteArray tthFor(const mx::SharedFile &f) override;
    QList<HostPort> altLocsFor(const QByteArray &sha1, const HostPort &exclude) override;
    void addAltLocs(const QByteArray &sha1, const QList<HostPort> &hosts) override;
    void reportUpload(const mx::TransferInfo &t) override;
    void reportUploadFinished(const QString &id) override;
    void noteIncomingHttp(const HostPort &peer, const QString &what) override;
    void noteFileRequest(const mx::SharedFile &f) override;          // [share-gnut]
    void noteFileBytes(const mx::SharedFile &f, qint64 bytes) override;

    // ---- SourceHost
    HostPort selfAddress() const override;
    QByteArray ownGuid() const override { return m_guid; }
    bool firewalled() const override;
    int connectTimeoutMs() const override;
    bool requestPush(GnutSource *s, const SourceDesc &d) override;
    void cancelPush(GnutSource *s) override;
    bool wantThex(const QString &downloadId) override;
    void thexLearned(const QString &downloadId, const ThexTree &t) override;
    void altLocsFound(const QString &downloadId, const QByteArray &sha1, const QList<HostPort> &direct,
                      const QList<PushLoc> &pushed, const QList<HostPort> &directTls = {}) override;
    void sourceLog(const QString &line) override;
    QTcpSocket *newSocket(bool peerTls, QObject *parent) override;   // [enc-1]
    QTcpSocket *makeSocket(bool peerTls, QObject *parent);
    void prepareSocket(QTcpSocket *s);   // [net-2] proxy / chosen adapter

    // ---- [enc-1] TLS (gnutella/encryption)
    TlsMode tlsMode() const;
    bool tlsAdvertised() const;             // we accept TLS and say so (handshake, hits, pongs, push)
    TlsStats tlsStats() const { return m_tls ? m_tls->stats : TlsStats(); }
    int encryptedLinks() const;             // connected ultrapeer links over TLS
    QString tlsCertificatePath() const;

private:
    // gnut_plugin.cpp
    void log(const QString &s);
    void emitStatus();
    void saveState();
    QVariant setting(const QString &key, const QVariant &fallback) const;
    int maxUltrapeers() const;
    quint32 ourSpeedKbps() const;   // [core-5] speed field of our hits, from identity/connection
    int uploadSlots() const;
    // [net-3] the shared upload slots while gnutella/uploadSlots is 0 and the core gives a pool
    mx::UploadSlots *slotPool() const;
    bool slotsBusy() const;
    // gnut_net.cpp
    void maintain();
    void startConnection(const HostPort &h, bool manual = false);
    void onHandshakeDone(UltrapeerConnection *c);
    void onConnectionClosed(UltrapeerConnection *c, const QString &reason);
    void onMessage(UltrapeerConnection *c, const Message &m);
    void onVendor(UltrapeerConnection *c, const Message &m);
    void sendQrp(UltrapeerConnection *c, bool force);
    void bootstrap();
    void queryGwc(const QString &url);
    void onGwcReply(QNetworkReply *r, const QString &url);
    void pingUhc(const QString &hostPort);
    void onUdpReadyRead();
    void learnExternalIp(UltrapeerConnection *c);
    QList<UltrapeerConnection *> connectedUps() const;
    void sendVendor(UltrapeerConnection *c, const QByteArray &vendor, quint16 id, quint16 version,
                    const QByteArray &body, const QByteArray &guid = QByteArray());
    // gnut_search.cpp
    struct SearchState;
    struct Finder;
    void sendSearch(SearchState &s, UltrapeerConnection *only = nullptr);
    void onQueryHit(UltrapeerConnection *c, const Message &m);
    void flushSearchHits();
    void searchTick();
    void sendFinderQuery(Finder &f);
    bool hitPassesFilter(const SearchState &s, const HitResult &r) const;
    void answerQueryStatus(UltrapeerConnection *c, const QByteArray &guid);
    void rememberServent(const SourceDesc &d);
    mx::SearchSource makeSource(const SourceDesc &d, quint32 speed, const QueryHit &qh) const;
    // gnut_serve.cpp
    void onNewConnection();
    void onSniffReadyRead(QTcpSocket *s);
    void handleGiv(QTcpSocket *s, const QByteArray &line);
    void answerIncomingHandshake(QTcpSocket *s, const HeaderBlock &h);
    void onQuery(UltrapeerConnection *c, const Message &m);
    void onPush(UltrapeerConnection *c, const Message &m);
    // [share-gnut] the two ends of a PUSH connect-back; each runs once per dial, whatever calls it
    void pushConnected(PushDial *d);
    void pushGivenUp(PushDial *d, bool timedOut, const QString &why);
    void dropPushDials();                                   // stop()
    void noteFileEvent(const QByteArray &sha1, FileEvent e);
    void rebuildShareIndex();
    void scheduleQrpUpdate();
    void sendPushProxyRequest(const HostPort &proxy, const QByteArray &guid, quint32 index);
    void noteReachable(quint32 peerIp, const QString &how);
    void noteFirewalledAgain(const QString &why);   // [share-gnut]
    int pushProxyCount() const;                     // [share-gnut] connected ultrapeers that are our push proxies
    void beginSniff(QTcpSocket *s);                         // [enc-1] watch the first bytes of a connection
    void onTlsIncoming(QTcpSocket *s, const QByteArray &first);
    bool ensureTls();
    TlsSocket::Policy tlsPolicy(bool peerTls) const;
    void applyTlsMode();

    mx::PluginContext m_ctx;
    bool m_inited = false, m_started = false;
    QString m_userAgent;
    QByteArray m_guid;
    QSet<quint16> m_mappedPorts;                    // [share-gnut] external TCP ports the router maps to our port
    mutable QSet<quint32> m_localIps;               // [share-gnut] this computer's IPv4 addresses (cached)
    mutable QElapsedTimer m_localIpsAge;
    quint16 m_port = 0;
    QTcpServer *m_server = nullptr;
    QUdpSocket *m_udp = nullptr;
    QNetworkAccessManager *m_nam = nullptr;
    HostCache m_hosts;
    QList<UltrapeerConnection *> m_conns;
    QSet<quint64> m_manualConnect;
    QTimer m_maintainTimer, m_saveTimer, m_searchTimer, m_hitFlushTimer, m_qrpTimer;
    QElapsedTimer m_uptime;
    qint64 m_lastGwc = 0, m_lastUhc = 0;
    int m_gwcInFlight = 0;
    QHash<QByteArray, QString> m_uhcPings;     // ping guid → UHC host:port
    QHash<QByteArray, qint64> m_udpCbGuids;
    quint32 m_externalIp = 0;
    bool m_reachable = false, m_udpReachable = false;
    QString m_reachableHow;
    QElapsedTimer m_cbAskedAt;             // [diag-1] first connect-back request of this round
    bool m_cbMissSaid = false;             // [net-612] "no TCP connect-back arrived" said for this round
    void askConnectBack(UltrapeerConnection *c);
    // [share-gnut] reachability that can go away; push proxies asked for when needed
    QElapsedTimer m_evidence;              // the last incoming connection (not valid: none yet)
    QElapsedTimer m_reachCheck;            // a running check: connect-backs asked for, waiting
    QElapsedTimer m_lastReachCheck;        // when the last check started
    void checkReachability();              // from maintain()
    void askPushProxies(bool setChanged);
    mx::NetworkStatus m_lastStatus;
    std::shared_ptr<TlsEngine> m_tls;        // [enc-1] created on first use (certificate in dataDir)
    QString m_tlsError;
    QSet<TlsSocket *> m_tlsHandshaking;

    // searches
    struct SearchState {
        mx::SearchQuery q;
        QList<QByteArray> guids;
        QElapsedTimer started, lastHit;
        int hits = 0;            // results kept
        bool done = false;
        bool full = false;       // [search-1] the search's list is full: the dynamic query stops (searchFull)
        QSet<QString> seen;
        QList<mx::SearchHit> pending;
        QSet<quint64> sentTo;    // connection addresses
        QStringList words;
    };
    QHash<quint32, SearchState> m_searches;
    QHash<QByteArray, quint32> m_queryGuids;   // our query GUID → search id
    QList<QByteArray> m_queryGuidOrder;
    struct Finder {
        QString downloadId;
        mx::FileHashes hashes;
        qint64 size = 0;
        QString name;
        qint64 lastQuery = 0;
        int queries = 0;
        QSet<QString> known;     // userId|addr already reported
    };
    QHash<QString, Finder> m_finders;
    QHash<QByteArray, QString> m_finderGuids;  // query GUID → downloadId
    qint64 m_lastFinderQuery = 0;
    QHash<QString, SourceDesc> m_servents;     // guid hex → last known address/proxies
    QList<QString> m_serventOrder;
    QHash<QString, int> m_thexState;           // downloadId → 1 in progress, 2 learned
    QList<QPointer<GnutSource>> m_sources;
    struct PushWait { QPointer<GnutSource> src; QPointer<BrowseClient> browse; qint64 deadline = 0; };
    QMultiHash<QByteArray, PushWait> m_pushWaits;
    QHash<quint32, QPointer<BrowseClient>> m_browses;

    // sharing
    QList<mx::SharedFile> m_shared;
    QList<QString> m_sharedLower;               // normalized names for matching
    QHash<QString, quint32> m_pathIndex;
    quint32 m_nextIndex = 1;
    QHash<quint32, int> m_byIndex;
    QHash<QByteArray, int> m_bySha1, m_byTth;
    QrpTable m_qrp{65536};
    QByteArray m_qrpDigest;
    quint32 m_qrpGeneration = 0;                // [share-gnut] grows when the table's content changes
    QHash<QByteArray, FileTrace> m_traces;      // [share-gnut] by SHA-1, the files shared now
    QList<QByteArray> m_browseCache;
    struct ThexEntry { QByteArray dime; QByteArray root; bool computing = false; qint64 lastUse = 0; };
    QHash<QByteArray, ThexEntry> m_thex;       // by sha1
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    QHash<QByteArray, QList<HostPort>> m_altLocs;
    // uploads
    QSet<UploadSession *> m_slotHolders;
    struct QueueEntry {
        QString key; QString id; QPointer<UploadSession> session; qint64 lastPoll = 0;
        // [glue-3] the queue entry is the upload row while the client waits (across reconnects)
        QString uploadId; mx::TransferInfo info; int priority = 0; bool forced = false; int reportedRank = -1;
    };
    void reportUploadQueue();            // [glue-3]
    void dropUnshared();                 // [net-3] stop uploads / queue places of files no longer shared
    void sortUploadQueue();
    QHash<QString, qint64> m_uploadBlocked;   // [glue-3] slot key (ip/file) → refused until (s) after a local cancel
    QList<QueueEntry> m_uploadQueue;
    QHash<QString, QPointer<UploadSession>> m_uploads;   // uploadId → session
    QSet<UploadSession *> m_sessions;
    UploadTurns m_uploadTurns;   // [slots-615] the one retry of the upload limit
    int m_uploadsDone = 0;
    // incoming sniffing
    QHash<QTcpSocket *, QByteArray> m_sniff;
    QHash<QString, qint64> m_recentPushes;     // "ip:port/index" → when
    // [share-gnut] PUSH connect-backs in flight. Each dial owns its socket and its timer until the socket is
    // connected (an upload session takes it) or the dial is given up (error, close, abort, timeout, the
    // socket destroyed, stop); the number in flight is the size of this set, so no path can leak a count
    QSet<PushDial *> m_pushDials;
    int m_pushTimeoutMs = 20000;
    // routing / dedupe of incoming queries
    QSet<QByteArray> m_seenQueries;
    QList<QByteArray> m_seenOrder;

    // stats
    struct Stats {
        int handshakesOk = 0, handshakesFailed = 0, qrpSent = 0, queriesSeen = 0, queriesAnswered = 0,
            hitsSent = 0, hitsReceived = 0, incomingHandshakes = 0, incomingHttp = 0, browsesServed = 0,
            pushesReceived = 0, givsReceived = 0, givsSent = 0, connectBacks = 0, gwcOk = 0, gwcFail = 0,
            uhcReplies = 0, pushProxyAcks = 0, tcpConnectBacksRequested = 0, droppedMessages = 0;
        // [share-gnut] what cannot work, by reason: PUSH messages not for us, with an address we cannot or may
        // not dial, repeated within 30 s, over the limit of 8 connect-backs, for an index we do not know
        // (dialled anyway); connect-backs that failed or timed out; queries both sides are firewalled for (and
        // of those, the ones we had a file for); hits dropped on a congested link
        int pushesNotOurs = 0, pushesBadAddress = 0, pushesRepeated = 0, pushesOverLimit = 0, pushesUnknownIndex = 0,
            pushConnectFailed = 0, pushTimedOut = 0, queriesBothFirewalled = 0, queriesBothFirewalledMatched = 0,
            hitsDropped = 0, pushProxyRequests = 0, reachableLost = 0;
        int selfDropped = 0;   // [share-gnut] round 2: hits, sources, PUSH and requests of ourselves dropped
        QStringList incomingAgents;
    } m_stats;
    int m_answeredSinceLog = 0, m_hitsSinceLog = 0;   // [iss-6] for the summary line
    Stats m_statsLogged;                              // [share-gnut] the counters at the last summary line
    qint64 m_answeredLogSecs = 0;
    // [maps-1] gnut_map.h
    std::shared_ptr<MessageCounts> m_messageCounts = std::make_shared<MessageCounts>();
    MapSearches m_mapSearches;
    mutable QByteArray m_mapCells;                    // the search table in parts, made again for a new generation
    mutable quint32 m_mapCellsOf = 0;
};

} // namespace mx::gnut

// SPDX-License-Identifier: GPL-3.0-or-later
// Ed2kCore: the shared eD2k engine behind the ED2K plugin (and, next, the Kad plugin):
// identity (user hash, ports), listening socket, UDP socket, server manager, peer connections with
// limits, the upload queue, running downloads (source finding, learned hashes) and the re-ask
// registry that keeps us from being banned.
#pragma once

#include "mx/typed_text.h"
#include "ed2k_util.h"
#include "ed2k_trace.h"
#include "kad/kad_wire.h"

#include "mx/plugin.h"
#include "mx/upload_slots.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;
class QTcpServer;
class QUdpSocket;

namespace mx::ed2k {

class ServerManager;
class UploadManager;
class UploadPacer;
class PeerConnection;
class Ed2kRangeSource;
struct PeerDescriptor;

// Hello capabilities we announce (also used by Kad: kadVersion / UDP ports)
struct LocalCaps {
    quint16 udpPort = 0;       // client UDP port (0 = no UDP re-ask support)
    quint16 kadPort = 0;
    quint8  kadVersion = 0;
    quint32 buddyIp = 0;       // Kad buddy (eD2k order) and its UDP port while we are firewalled
    quint16 buddyPort = 0;
    bool    directCallback = false;   // firewalled, but UDP open: OP_DIRECTCALLBACKREQ works
};

// What the Kad node tells the shared engine (hello client ID, which sources we can use)
struct KadState {
    bool running = false;
    bool connected = false;
    bool tcpFirewalled = true;
    quint32 ip = 0;            // eD2k order, 0 = unknown
    bool udpChecked = false;   // [diag-1] the Kad UDP firewall test has a verdict ...
    bool udpOpen = false;      // ... and the shared UDP socket is reachable
    bool directCallback = false;   // [iss-11] N1 we offer direct callbacks (TCP firewalled, UDP open and verified)
};

struct DownloadCtx {
    QString id;
    mx::FileHashes hashes;
    qint64 size = 0;
    QString name;
    bool findingSources = false;
    bool hashsetKnown = false;
    // [aich-615] the AICH root is trusted: it came with the download or enough sources agree (learnAich); then sources
    // are not asked for it any more. "Came with the download": the engine hands a plugin only the root it trusts (a
    // link's h=, the root of a search result the user started, as eMule takes both); never an unconfirmed hint's root
    // (Download::findSources, openSource and networkCameUp drop it, [aich-615] r2)
    bool aichKnown = false;
    QByteArray ownAich;                           // [aich-615] the root the download came with: no vote replaces it
    bool aichConflictLogged = false;              // [aich-615] a source's root that differs from it was logged
    QHash<QByteArray, QSet<quint32>> aichVotes;   // aich -> the /20 networks of the sources that sent it (bounded)
    qint64 nextServerAskMs = 0;
    QSet<QString> knownSources;                   // peer keys already reported
    QList<QByteArray> partHashes;                 // verified hashset (for serving the partial file)
};

class Ed2kCore : public QObject {
    Q_OBJECT
public:
    explicit Ed2kCore(QObject *parent = nullptr);
    ~Ed2kCore() override;

    // init() is idempotent: the first facade (ED2K or Kad plugin) initialises the shared engine.
    void init(const mx::PluginContext &ctx);
    bool initialized() const { return m_inited; }
    // The engine runs while at least one facade uses it. Servers only run for the ED2K facade.
    enum Facade { FacadeEd2k = 1, FacadeKad = 2 };
    void acquire(int facade);
    void release(int facade);
    bool facadeActive(int facade) const { return (m_facades & facade) != 0; }
    void start() { acquire(FacadeEd2k); }
    void stop() { release(FacadeEd2k); }
    bool running() const { return m_running; }

    // ---- identity / config
    const mx::PluginContext &ctx() const { return m_ctx; }
    const Config &cfg() const { return m_cfg; }
    QString dataDir() const { return m_dataDir; }
    QByteArray userHash() const { return m_userHash; }
    QString nick() const;
    QString clientName() const;
    quint32 emuleVersionTag() const;            // CT_EMULE_VERSION value
    quint16 tcpPort() const { return m_tcpPort; }
    qint64 peerConnectTimeoutMs() const;   // [net-2] connection/connectTimeoutSec
    bool listening() const { return m_listening; }
    mx::TypedText tcpBindError() const { return m_tcpError; }   // [diag-1]; [lang-1] review 3: typed
    mx::TypedText udpBindError() const { return m_udpError; }
    quint16 wantedUdpPort() const { return m_wantUdp; }
    LocalCaps &caps() { return m_caps; }
    bool cryptSupported() const { return m_cryptSupported; }
    bool cryptRequested() const { return m_cryptRequested; }
    bool cryptRequired() const { return m_cryptRequired; }
    bool allowLan() const { return m_allowLan; }
    int uploadSlots() const;
    // [limit-616] eMule-like: under an upload limit a new slot only while every running upload keeps at least
    // minSlotBps() (at least two slots run whatever the limit); slots that run are never cut when the limit is lowered.
    // [limit-616] r2 every upload counts, whatever its network: the eD2k uploads that run and the uploads of the other
    // networks that want more (RateLimiter::wantingFlows)
    static int minSlotBps(int limitBps) { return qMax(5 * 1024, limitBps / 20); }
    bool rateAllowsSlot(int running) const;
    // [net-3] the shared upload slots (transfers/maxUploads over the OctoMX network, eD2k and
    // Gnutella) while ed2k/uploadSlots is 0 and the core gives a pool; null: uploadSlots() is eD2k's own
    mx::UploadSlots *slotPool() const;
    QNetworkAccessManager *nam();
    // [iss-11] every list eD2k and Kad download (server.met, nodes.dat) goes through here: with MX_LOOPBACK_ONLY
    // (tests) only from this computer, redirects included; nullptr (and a log line) when refused
    QNetworkReply *getList(QNetworkRequest req);
    qint64 nowMs() const { return m_clock.elapsed(); }

    // ---- server state (convenience)
    ServerManager *servers() const { return m_servers; }
    UploadManager *uploads() const { return m_uploads; }
    UploadPacer *uploadPacer() const { return m_pacer; }   // [slots-615] the one retry of the upload limit
    // [share-ed2k] 4 the counted steps of uploads (Ed2kPlugin::uploadTrace hands them out)
    UploadTrace &trace() { return m_trace; }
    const UploadTrace &trace() const { return m_trace; }
    // [share-ed2k] 1b the sources of our running downloads (source exchange answers)
    const QList<QPointer<Ed2kRangeSource>> &rangeSources() const { return m_sources; }
    quint32 clientId() const;                   // 0 if not connected
    bool lowId() const;
    quint32 serverIp() const;                   // current server or 0
    quint16 serverPort() const;
    quint32 publicIp() const;                   // learned from server (eD2k order) or 0

    // ---- UDP
    bool sendUdp(quint32 ip, quint16 port, const QByteArray &datagram);
    void accountUdp(int dir, const QByteArray &datagram);   // [glue-3] bandwidth graph
    quint16 udpLocalPort() const;
    // eMule client UDP (0xC5), obfuscated with the receiver's user hash when it is given and we
    // know our public IP
    bool sendClientUdp(quint32 ip, quint16 port, quint8 opcode, const QByteArray &payload, const QByteArray &obfuscateForUserHash);
    // set by the Kad plugin: tries our Kad keys as well (KadID, receiver verify key)
    std::function<kad::Deobfuscated(quint32 ip, const QByteArray &raw)> deobfuscator;
    // set by the Kad plugin: KADEMLIA_CALLBACK_REQ via the source's buddy
    std::function<bool(const PeerDescriptor &peer, const QByteArray &fileHash)> kadBuddyCallback;

    // ---- Kad state
    KadState &kadState() { return m_kad; }
    const KadState &kadState() const { return m_kad; }
    quint32 helloClientId() const;              // client ID we put into hellos (server ID, Kad IP, or 1)
    bool canAcceptIncoming() const;             // others can connect to us (HighID or Kad open)
    bool firewalledForPeers() const { return !canAcceptIncoming(); }
    bool sendDirectCallback(const PeerDescriptor &peer);   // OP_DIRECTCALLBACKREQ to a type-6 Kad source

    // ---- peers
    // Outgoing connection subject to the connection limits (deferred if needed).
    PeerConnection *connectPeer(const PeerDescriptor &d, bool allowObfuscation = true);
    // [kad-616] an open connection with that client, through the hello: the user hash if given (16 bytes) and the
    // address, else the address and its listen port (port 0: any connection from that address). eMule keeps one
    // connection per client: a second one we open replaces the first on its side (ClientList AttachToAlreadyKnown drops
    // the old socket), and whatever ran on the first goes with it, the Kad buddy link too. Who connects for its own
    // reasons uses this one instead. Without a hash, two clients behind one NAT address with the same listen port
    // (rare: each needs a forwarded port of its own) look alike and the other one's connection may be taken; eMule's
    // AttachToAlreadyKnown matches by address the same way. Left so.
    PeerConnection *connectedPeer(const QByteArray &userHash, quint32 ip, quint16 port) const;
    // [kad-616] r5 a connection of ours to that client that is still being made (in the line, connecting, or in its
    // hello), matched by what it was started with (the same rule as connectedPeer). Two sources that start together, or
    // waiters whose connection closed, would otherwise each dial: one connection is made, the others wait for it
    PeerConnection *connectingPeer(const QByteArray &userHash, quint32 ip, quint16 port) const;
    // [iss-11] H1, N1 a connection somebody waits for. It is started at once, not queued behind the source connects
    // and not counted in their limits (ed2k/maxConnections, ed2k/maxHalfOpen, ed2k/maxConnectsPer5s), but each
    // kind of asker has a budget of its own (connections started in any 5 s, connections not yet through the
    // hello), and all of them together at most kPriorityOverCap connections above ed2k/maxConnections (the
    // callbacks asked by others at most half of them, and with the table at the limit each of the two kinds at
    // most kPriorityOverCap / 4 open connections), one at a time to the same address:
    //  * Asked by others, whom we cannot check: the server's callback (only from the server we are logged in to,
    //    while we have a LowID) and the direct UDP callback (only while Kad is firewalled for TCP and open for
    //    UDP, one per address in 3 minutes). eMule keeps both under TooManySockets() (20 per 5 s, the half-open
    //    limit); here together at most 20 per 5 s and 8 half-open, each of the two at most 12 and 5.
    //  * Asked by our buddy (the Kad callback, only from the buddy connection, only for a file of ours): at most
    //    10 per 5 s and 8 half-open. eMule: TryToConnect(true), no limit.
    //  * Our own: the connection to a buddy, the Kad firewall checks, an upload slot for a client that is not
    //    connected (eMule: TryToConnect(true)): with the buddy's callbacks at most 20 half-open.
    // A flood of the first kind therefore never blocks the second and third. The callbacks (not our own) are
    // logged here: made, or dropped with the reason, the dropped ones at most one line per kind and 10 s
    // with the number dropped. *why (if given) says why it was not made.
    enum class Asker { Server, Direct, Buddy, Own };
    static constexpr int kPriorityOverCap = 40, kPriorityHalfOpen = 20;
    static constexpr qint64 kMinAttemptMs = 3000;   // [iss-14] the least time a connection leaving the line gets
    PeerConnection *connectPeerNow(const PeerDescriptor &d, Asker who, const char *what, QString *why = nullptr);
    static bool forUpload(const PeerConnection *pc);   // [share-ed2k] 4 made for a callback or an upload slot
    int callbackConnectsStarted(Asker who) const { return m_askerStarted.value(int(who)); }   // tests
    int callbackConnectsHalfOpen(Asker who) const;                                              // tests
    // tests: a client UDP packet (plain) as if it came from ip:port (UDP senders are not checked: spoofed ones too)
    void testClientUdp(quint32 ip, quint16 port, const QByteArray &plain) { handleClientUdp(ip, port, plain, false); }
    void logDropped(Asker who, const QString &line);   // at most one line per kind and 10 s, with the count
    int connectionCount() const { return int(m_peers.size()); }
    // [iss-11] H1 what the connection table holds: "N of M: a connecting, b in the hello, c downloading
    // (sources), d uploading, e other (queued, callbacks, Kad)", and the counts (tests)
    struct TableCounts { int all = 0, connecting = 0, hello = 0, download = 0, upload = 0, other = 0, priority = 0; };
    TableCounts tableCounts() const;
    QString tableText() const;
    void obfuscationCounts(int *obfuscated, int *all) const;   // [enc-1] open peer connections
    int rateDownBps() const { return m_rateDown; }
    int rateUpBps() const { return m_rateUp; }
    void registerSource(Ed2kRangeSource *s);
    Ed2kRangeSource *sourceWaitingFor(const PeerConnection *pc) const;   // [kad-616] r4 Ed2kRangeSource::waitsFor
    QList<Ed2kRangeSource *> sourcesWaitingForClientOf(const Ed2kRangeSource *holder) const;   // [kad-616] r6
    void unregisterSource(Ed2kRangeSource *s);
    bool isOwnAddress(quint32 ip, quint16 port) const;
    // [share-ed2k] round 2 a source that is this program: our user hash, our LowID on the server we are logged in to,
    // our TCP port at our public address (the server's word or Kad's) or at an address of this computer
    bool isSelfPeer(const PeerDescriptor &p) const;
    bool acceptableSourceIp(quint32 ip) const;

    // Re-ask registry (per peer + file). Keeps us below eMule's ban thresholds across
    // RangeSource objects and restarts.
    qint64 msSinceAsk(const QString &peerKey, const QByteArray &fileHash) const;   // -1 = never
    void noteAsk(const QString &peerKey, const QByteArray &fileHash);
    // The user stopped a transfer that had its upload slot (pause, remove, closing the program). When
    // the user starts it again the source is asked at once instead of after the rest of the 29 minutes:
    // the slot is gone anyway, waiting gains nothing. At most EARLY_ASKS_MAX asks that the uploader
    // counts (sooner than MIN_REQUESTTIME_MS) per source and file; kept in state.json.
    void noteUserStop(const QString &peerKey, const QByteArray &fileHash);
    bool takeEarlyAsk(const QString &peerKey, const QByteArray &fileHash);
    // [share-ed2k] round 2 per client as eMule (see the .cpp); peerComplete: the client has the whole file
    bool sourceExchangeAllowed(const QString &peerKey, const QByteArray &fileHash, bool peerComplete);
    void noteSourceExchange(const QString &peerKey, const QByteArray &fileHash);

    // ---- downloads
    DownloadCtx *ensureDownload(const QString &id, const mx::FileHashes &h, qint64 size, const QString &name);
    DownloadCtx *download(const QString &id);
    QList<DownloadCtx *> downloadsByHash(const QByteArray &ed2k);
    void findSources(const QString &id, const mx::FileHashes &h, qint64 size, const QString &name);
    void stopFindSources(const QString &id);
    void learnHashset(const QByteArray &fileHash, const QList<QByteArray> &parts);
    // [aich-615] eMule's rule for a root from other clients (SHAHashSet.cpp UntrustedHashReceived), stricter where the
    // .cpp says: no change once trusted, at most kAichMaxRoots roots and kAichMaxVotes votes per download
    static constexpr int kAichMinSources = 10, kAichMinPercent = 92, kAichMaxRoots = 16, kAichMaxVotes = 512;
    void learnAich(const QByteArray &fileHash, const QByteArray &aich, quint32 fromIp);
    void addSources(const QByteArray &fileHash, const QList<PeerDescriptor> &list, const QString &origin,
                    mx::Net net = mx::Net::ED2K);
    bool hashsetKnown(const QByteArray &fileHash) const;

    // ---- shared files
    void setSharedFiles(const QList<mx::SharedFile> &files);
    bool sharedFile(const QByteArray &ed2k, mx::SharedFile *out) const;
    int sharedCount() const { return int(m_shared.size()); }
    // Partially downloaded files (the library exposes their verified parts through read()):
    bool isPartialFile(const QByteArray &ed2k) const;
    QList<bool> availableParts(const QByteArray &ed2k, qint64 size);   // cached ~30 s
    // <count 2><bitmap> of our verified parts (eMule part status), or <0 2> if we have nothing; [share-ed2k] 1d
    // zeroWhenNone false (OP_FILESTATUS, OP_REASKACK: there <0> means "complete"): the count and no bit
    QByteArray partStatus(const QByteArray &ed2k, qint64 size, bool zeroWhenNone = true);
    static QList<bool> partsFromRanges(QList<QPair<qint64, qint64>> ranges, qint64 size);   // [share-ed2k]
    QList<mx::SharedFile> servedPartials() const;   // [share-ed2k] 1a running downloads a server may list
    QList<QByteArray> downloadPartHashes(const QByteArray &ed2k) const;

    void log(const QString &text);

signals:
    void statusChanged();
    void serversChanged();
    void searchHits(quint32 queryId, const QList<mx::SearchHit> &hits);
    void searchDone(quint32 queryId);
    void searchCut(quint32 queryId, const mx::SearchCut &cut);   // [iss-2]
    void sourcesFound(const QString &downloadId, const QList<mx::SearchSource> &sources);
    void hashesLearned(const QString &downloadId, const mx::FileHashes &more);
    void hashSetLearned(const QString &downloadId, const QString &kind, qint64 unitSize, const QList<QByteArray> &hashes);
    void uploadChanged(const mx::TransferInfo &upload);
    void uploadFinished(const QString &uploadId);
    void logMessage(const QString &text);
    void serverMessage(const QString &serverId, const QString &text);   // [glue-2]
    // raw UDP datagrams not handled by eD2k server code (eMule client UDP 0xC5, Kad 0xE4/0xE5)
    void udpDatagram(quint32 ip, quint16 port, const QByteArray &datagram);
    // Kad datagram (plain, 0xE4/0xE5 first) with the obfuscation verify keys it carried
    void kadDatagram(quint32 ip, quint16 port, const QByteArray &plain, bool obfuscated, quint32 receiverVerifyKey,
                     quint32 senderVerifyKey);
    // Kad-related TCP packets on peer connections (OP_KAD_FWTCPCHECK_ACK, OP_FWCHECKUDPREQ, OP_CALLBACK, buddy pings)
    void kadTcpPacket(mx::ed2k::PeerConnection *pc, quint8 opcode, const QByteArray &payload);
    // every finished peer handshake (Kad: buddy connections, bootstrap from hellos with a Kad port)
    void peerHandshake(mx::ed2k::PeerConnection *pc);

private:
    void onNewConnection();
    void onUdpReadyRead();
    void handleClientUdp(quint32 ip, quint16 port, const QByteArray &plain, bool obfuscated);
    void startBase();
    void stopBase();
    void adoptPeer(PeerConnection *pc);
    void onPeerHandshake(PeerConnection *pc);
    void onCallbackRequested(quint32 ip, quint16 port, quint8 cryptOptions, const QByteArray &userHash);
    void tick();
    void startPendingConnects();
    void loadState();
    void saveState();
public:
    QList<mx::MemoryUse> memoryUse() const;   // [iss-11]
private:
    bool bindListener();

    mx::PluginContext m_ctx;
    Config m_cfg;
    QString m_dataDir;
    QByteArray m_userHash;
    quint16 m_tcpPort = 4662;
    quint16 m_udpPort = 4672;
    bool m_listening = false;
    mx::TypedText m_tcpError, m_udpError;   // [diag-1]
    quint16 m_wantUdp = 0;
    bool m_running = false;
    bool m_inited = false;
    int m_facades = 0;
    KadState m_kad;
    QHash<quint32, qint64> m_directCallbackLog;   // ip -> last OP_DIRECTCALLBACKREQ accepted (ms)
    bool m_cryptSupported = true, m_cryptRequested = false, m_cryptRequired = false;
    bool m_allowLan = false;
    LocalCaps m_caps;
    QElapsedTimer m_clock;
    QTcpServer *m_listener = nullptr;
    QUdpSocket *m_udp = nullptr;
    QNetworkAccessManager *m_nam = nullptr;
    ServerManager *m_servers = nullptr;
    UploadManager *m_uploads = nullptr;
    UploadPacer *m_pacer = nullptr;   // [slots-615]
    QList<QPointer<PeerConnection>> m_peers;
    QList<QPointer<PeerConnection>> m_pendingConnects;
    QList<QPointer<Ed2kRangeSource>> m_sources;
    QHash<QString, qint64> m_askLog;        // "<peer>|<filehex>" -> epoch ms
    struct EarlyAsk { bool stopped = false; int used = 0; qint64 lastMs = 0; };
    QHash<QString, EarlyAsk> m_early;       // same key: transfers the user stopped, early asks spent
    QHash<QString, qint64> m_sxLog;          // [share-ed2k] round 2 client -> when it was last asked for sources
    QHash<QByteArray, qint64> m_sxFileLog;   // [share-ed2k] round 2 file -> when a client was last asked for its sources
    QHash<QString, DownloadCtx> m_downloads;
    QHash<QByteArray, mx::SharedFile> m_shared;
    QList<QByteArray> m_servedPartialKeys;   // [share-ed2k] 1a what the server manager was given last
    UploadTrace m_trace;                     // [share-ed2k] 4
    struct PartCache { qint64 atMs = -1; QList<bool> parts; };
    QHash<QByteArray, PartCache> m_partCache;
    mutable QSet<quint32> m_localIps;          // [share-ed2k] round 2 this computer's IPv4 addresses (eD2k order) ...
    mutable qint64 m_localIpsAtMs = -1;        // ... looked up at most once a minute
    QTimer m_tick;
    // [iss-11] N1 the budgets of connectPeerNow: the start times of the last 5 s per asker, counts, dropped lines
    QHash<int, QList<qint64>> m_askerStarts;
    QHash<int, int> m_askerStarted;
    struct DropLine { qint64 since = -1; int more = 0; QString last; };
    QHash<int, DropLine> m_dropLines;
    bool m_udpRefusedSaid = false;   // [iss-11] G-2
    void flushDropLines(bool all);
    qint64 m_lastHalfOpenWindowMs = 0;
    int m_connectsInWindow = 0;
    qint64 m_closedIn = 0, m_closedOut = 0, m_prevIn = 0, m_prevOut = 0;
    int m_rateDown = 0, m_rateUp = 0;
    int m_tickCount = 0;
};

} // namespace mx::ed2k

// SPDX-License-Identifier: GPL-3.0-or-later
// eD2k servers: one TCP session (ServerConnection) and the list / auto-connect / UDP status
// logic around it (ServerManager).
#pragma once

#include "ed2k_connection.h"
#include "ed2k_map.h"
#include "ed2k_opcodes.h"
#include "ed2k_search.h"
#include "ed2k_servermet.h"
#include "ed2k_util.h"

#include "mx/log_text.h"
#include "mx/types.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QQueue>
#include <QtCore/QSet>
#include <QtCore/QTimer>

class QNetworkReply;
class QUdpSocket;

namespace mx::ed2k {

class Ed2kCore;

class ServerConnection : public QObject {
    Q_OBJECT
public:
    enum State { Connecting, LoggingIn, Connected, Closed };
    ServerConnection(Ed2kCore *core, const ServerInfo &info, bool obfuscated, QObject *parent = nullptr);
    ~ServerConnection() override;
    void start();
    void close(const QString &reason);

    State state() const { return m_state; }
    const ServerInfo &info() const { return m_info; }
    QString id() const { return m_info.id(); }
    bool obfuscated() const { return m_obfuscated; }
    bool wasTcpConnected() const { return m_tcpConnected; }   // [iss-11] the TCP connection was made (then the login failed)
    quint32 clientId() const { return m_clientId; }
    bool lowId() const { return isLowId(m_clientId); }
    quint32 tcpFlags() const { return m_tcpFlags; }
    quint32 reportedIp() const { return m_reportedIp; }
    qint64 connectedForMs() const { return m_loginClock.isValid() ? m_loginClock.elapsed() : 0; }
    quint8 lastSentOpcode() const { return m_lastOpcode; }   // [share-ed2k] 4 (what an OP_REJECT refers to)

    void sendSearch(const QByteArray &payload);
    void sendQueryMore();
    void sendGetSources(const QByteArray &hash, qint64 size);
    void sendOfferFiles(const QList<mx::SharedFile> &files, bool complete = true);
    // [share-ed2k] 1a each file with its own mark: complete, or still downloading (eMule CreateOfferedFilePacket)
    void sendOfferFiles(const QList<mx::SharedFile> &files, const QList<bool> &complete);
    void sendCallbackRequest(quint32 lowId);

signals:
    void loggedIn();
    void closed(const QString &reason);
    void serverMessage(const QString &text);
    void statusUpdated(quint32 users, quint32 files);
    void identUpdated(const QString &name, const QString &description);
    void searchResults(const QList<mx::ed2k::SearchResultEntry> &results, bool more);
    void sourcesFound(const QByteArray &fileHash, const QList<mx::ed2k::PeerDescriptor> &sources);
    void callbackRequested(quint32 ip, quint16 port, quint8 cryptOptions, const QByteArray &userHash);
    void callbackFailed();
    void rejected();
    void serverListReceived(const QList<mx::ed2k::ServerInfo> &servers);

private:
    void onConnected();
    void onPacket(const mx::ed2k::Packet &p);
    void send(quint8 opcode, const QByteArray &payload, bool allowPack = false);

    Ed2kCore *m_core;
    ServerInfo m_info;
    bool m_obfuscated;
    bool m_tcpConnected = false;
    Ed2kConnection *m_conn = nullptr;
    State m_state = Connecting;
    quint32 m_clientId = 0;
    quint8 m_lastOpcode = 0;   // [share-ed2k]
    quint32 m_tcpFlags = 0;
    quint32 m_reportedIp = 0;
    QElapsedTimer m_loginClock, m_lastSend;
    QTimer m_loginTimeout, m_keepAlive;
};

// One keyword search: TCP on the connected server (+ "more" pages) and UDP on other servers.
struct ServerSearch {
    quint32 queryId = 0;
    QByteArray payload;
    int maxResults = 2000;
    int results = 0;
    int moreRequests = 0;
    bool cutSent = false;          // [iss-2] "more exist" reported
    bool full = false;             // [search-1] the search's list is full: no more pages, no further server
    bool tcpSent = false, tcpDone = false, udpDone = false;
    QList<QPair<quint32, quint16>> udpTargets;   // server ip/port still to ask
    qint64 createdMs = 0, lastUdpMs = 0, tcpSentMs = 0;
    QSet<QByteArray> seen;
};

class ServerManager : public QObject {
    Q_OBJECT
public:
    explicit ServerManager(Ed2kCore *core);
    ~ServerManager() override;

    void load();                 // dataDir/server.met (+ seed list)
    void save(bool waitForDisk = false);   // [freeze-611] by the writer's thread; waitForDisk: on the disk when it returns
    void start();
    void stop();

    QList<mx::ServerEntry> entries() const;
    void addServer(const QString &address, const QString &name, bool isStatic = true);
    void removeServer(const QString &id);
    void connectServer(const QString &id);
    // [share-ed2k] issue 55 the user connects to this server by hand: it is remembered at once (server.met written
    // before the connect, so a crash later loses nothing) and tried first from then on, also after a restart
    void chooseServer(const QString &id);
    QString chosenServer() const { return m_chosenId; }
    void disconnectServer(const QString &id);
    void reconnectCurrent();     // [diag-1] log in again (a new client ID after a port mapping)
    void fetchServerList(const QString &url);
    void mergeServers(const QList<ServerInfo> &list, bool fromTrustedSource);
    const QList<ServerInfo> &list() const { return m_servers; }

    ServerConnection *current() const;   // logged-in connection or nullptr
    // [iss-15] #41 offered to the server we are logged in to (cleared at every login, switch and disconnect)
    bool offered(const QByteArray &ed2kHash) const { return current() && m_offered.contains(ed2kHash); }
    // [kad-4] for the Connection Test: shared files offered to that server of those that can be, and the callback
    // requests (OP_CALLBACKREQUESTED: someone wants a LowID user to connect) this session
    int offeredCount() const { return current() ? int(m_offered.size()) : 0; }
    // [share-ed2k] B5 what this server can take: files still downloading included, files over 4 GB only when it
    // supports them; fileCap() is its soft limit or else its hard limit (0: none known)
    int offerableCount() const;
    // [i2p-616] the same two counts in shared files, as Shared Files and the local API count them: a file shared under
    // two paths is one file at the server but two shared files. copies: the shared files of each eD2k hash
    int offeredCount(const QHash<QByteArray, int> &copies) const;
    int offerableCount(const QHash<QByteArray, int> &copies) const;
    int fileCap() const;
    // [share-ed2k] 1a files still downloading that can be offered (a part verified, the hashset known); the core
    // sends the list when it changes. A file that leaves it (cancelled) is forgotten; one that moves to the
    // complete list is offered again as complete.
    void setPartialFiles(const QList<mx::SharedFile> &files);
    // [share-ed2k] round 2, for the published view (Ed2kPlugin::publishInfo): what became of one file on this login,
    // from memory (the plan is made again when the lists, the offers or the server changed: on the next tick, or
    // here when it is asked first; [win-604] right after a login it said "not known" until the next tick)
    struct OfferState {
        enum Kind { NotKnown, Offered, Queued, OverCap } kind = NotKnown;
        qint64 offeredAtMs = 0;   // Offered: when it first went out on this login (ms since the epoch)
        qint64 dueMs = 0;         // Queued: when its packet is due (ms since the epoch)
        int cap = 0;              // OverCap: the server's limit (files)
    };
    OfferState offerState(const QByteArray &ed2kHash);
    int callbackRequests() const { return m_callbackRequests; }
    bool isConnecting() const { return !m_attempts.isEmpty(); }
    mx::TypedText statusText() const;   // [lang-1] review 3: typed

    // operations on the current server (no-ops if offline)
    void search(const mx::SearchQuery &q);
    void cancelSearch(quint32 queryId);
    void searchFull(quint32 queryId);   // [search-1] NetworkPlugin::searchFull
    void requestSources(const QByteArray &hash, qint64 size, bool urgent = false);
    void publishFiles(const QList<mx::SharedFile> &files);   // full list; incremental offers
    bool requestCallback(quint32 lowId, quint32 serverIp, quint16 serverPort);

    void handleUdp(quint32 ip, quint16 port, const QByteArray &datagram);

    // [maps-1] ed2k_map.cpp: the servers, the user's files on ours and the last searches, from memory; sends nothing
    void fillMap(mx::NetworkMap *m);
    SearchRecorder &recorder() { return m_recorder; }
    const SearchRecorder &recorder() const { return m_recorder; }

signals:
    void changed();                         // list or state changed
    void connectedChanged();
    void searchHits(quint32 queryId, const QList<mx::SearchHit> &hits);
    void searchDone(quint32 queryId);
    void searchCut(quint32 queryId, const mx::SearchCut &cut);   // [iss-2]
    void sourcesFound(const QByteArray &fileHash, const QList<mx::ed2k::PeerDescriptor> &sources, const QString &origin);
    void callbackRequested(quint32 ip, quint16 port, quint8 cryptOptions, const QByteArray &userHash);
    void log(const QString &text);
    void serverMessage(const QString &serverId, const QString &text);   // [glue-2]

private:
    void tick();
    void autoConnect();
    void tryConnect(int index, bool manual);
    void onLoggedIn(ServerConnection *c);
    void onClosed(ServerConnection *c, const QString &reason);
    void onSearchResults(const QList<SearchResultEntry> &r, bool more);
    void finishTcpSearch(quint32 qid);
    void maybeFinishSearch(quint32 qid);
    void pumpSearch();
    void pumpUdpSearch();
    void pumpSources();
    void pumpUdpPings();
    void pumpOffers();
    void refreshOfferPlan();   // [share-ed2k] round 2
    struct OfferCandidate { mx::SharedFile file; bool complete = true; };
    QList<OfferCandidate> offerCandidates(const ServerConnection *c) const;   // [share-ed2k] in the order they are offered
    void sendUdp(const ServerInfo &s, quint8 opcode, const QByteArray &payload);
    int indexOf(const QString &id) const;
    int indexOfIp(quint32 ip, quint16 port = 0) const;
    QList<int> connectOrder() const;
    void emitHits(ServerSearch &s, const QList<SearchResultEntry> &r, const QString &server, bool tcp);   // [maps-1] who sent them
    void pumpUdpSources();
    struct UdpSrcReq { quint32 ip; quint16 port; quint32 udpFlags; QByteArray hash; qint64 size; };
    QQueue<UdpSrcReq> m_udpSrcQueue;

    Ed2kCore *m_core;
    QList<ServerInfo> m_servers;
    QList<QPointer<ServerConnection>> m_attempts;
    QPointer<ServerConnection> m_current;
    QHash<QString, int> m_attemptRank;   // [iss-11] server id -> place in connectOrder() of an automatic attempt
    int m_currentRank = -1;              // the current server's place; -1 = chosen by the user (never replaced)
    // [iss-11] #42: the server the user chose (Connect) until its outcome is known; what became of it,
    // shown in the status line for a while; the last message each server sent while we tried it
    QString m_manualId;
    QString m_chosenId;   // [share-ed2k] issue 55 (ServerInfo::chosen of that entry in server.met)
    mx::TypedText m_manualNote;
    qint64 m_manualNoteUntilMs = 0;
    // [iss-11] L4 the server's last message, kept as the reason of a refusal or a drop only when nothing came
    // after it (an ID, a status: then it was a greeting) and the connection ended within 5 s of it
    struct ServerMessage { QString text; qint64 ms = 0; bool greeting = false; };
    QHash<QString, ServerMessage> m_lastServerMessage;
    QString refusalMessage(const ServerConnection *c) const;
    mx::TypedText failureText(const ServerConnection *c, const QString &reason, bool lower) const;
public:
    static qint64 fastDropBackoffMs(quint32 n);   // [iss-11] M1
    static inline qint64 s_offerEveryMs = 60000;   // [iss-11] L2 eMule's ED2KREPUBLISHTIME; tests shorten it
private:
    bool m_running = false;
    bool m_manualDisconnect = false;
    int m_consecutiveFailures = 0;
    qint64 m_nextAutoConnectMs = 0;
    QTimer m_tick;
    QElapsedTimer m_clock;
    // searches
    QHash<quint32, ServerSearch> m_searches;
    QList<quint32> m_tcpQueue;
    quint32 m_tcpActive = 0;
    quint32 m_udpActive = 0;
    // sources
    struct SrcReq { QByteArray hash; qint64 size; };
    QQueue<SrcReq> m_srcQueue;
    QHash<QByteArray, qint64> m_srcLastAsked;
    qint64 m_lastSrcSentMs = 0;
    qint64 m_lastUdpSrcMs = 0;
    // offers
    QList<mx::SharedFile> m_shared;
    QList<mx::SharedFile> m_partial;      // [share-ed2k] 1a
    struct Offered { bool complete = false; qint64 atMs = 0; };
    QHash<QByteArray, Offered> m_offered;   // [share-ed2k] hash -> offered as complete, first offered at (epoch ms)
    // [share-ed2k] round 2 the files still to offer on this login: hash -> their place in the queue (-1: beyond the
    // server's limit), made again when what it depends on changed
    struct PlanKey {
        const ServerConnection *c = nullptr; quint32 clientId = 0; quint64 lists = 0; qsizetype offered = -1; int cap = 0; quint32 flags = 0;
        bool operator==(const PlanKey &o) const
        { return c == o.c && clientId == o.clientId && lists == o.lists && offered == o.offered && cap == o.cap && flags == o.flags; }
    };
    PlanKey m_planKey;
    quint64 m_listGen = 0;
    QHash<QByteArray, int> m_queuePos;
    qint64 m_lastOfferMs = 0;
    bool m_capLogged = false;             // [share-ed2k] B5 the cap was said in the log on this login
    int m_callbackRequests = 0;   // [kad-4]
    // [maps-1]
    SearchRecorder m_recorder;
    qint64 m_loginAtMs = 0, m_lastOfferAtMs = 0;   // of the current server, ms since the epoch
    int m_planWaiting = 0, m_planOver = 0, m_planTooLarge = 0;   // counts of the offer plan
    int m_overNetworkLimit = 0;           // shared files larger than eD2k can have
    // udp pings
    int m_pingCursor = 0;
    qint64 m_lastPingMs = 0;
    bool m_fetching = false;
    qint64 m_lastSaveMs = 0;
    bool m_dirty = false;
};

} // namespace mx::ed2k

// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek module: the plugin.
//   slsk_plugin.cpp   settings, log in / out, listeners, status, diagnostics, private messages
//   slsk_server.cpp   the server connection and its messages, the distributed search network (as a leaf)
//   slsk_peers.cpp    connections to and from other users (direct, indirect, obfuscated), their messages;
//                     who somebody is: a name in a connection is a claim until the server's address for
//                     that user fits, and nothing is done for a claim
//   slsk_search.cpp   our searches, answering searches, browse, whois
//   slsk_source.*     a download source (RangeSource)
//   slsk_upload.*     the upload queue
//   slsk_shares.*     what others see of the shared files;  slsk_link.*, slsk_proto.*: wire format
#pragma once

#include "slsk_link.h"
#include "slsk_proto.h"
#include "slsk_shares.h"
#include "slsk_trace.h"
#include "soulseek_plugin.h"

#include "mx/plugin.h"
#include "mx/upload_slots.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>

#include <functional>
#include <memory>

class QTcpServer;
class QTcpSocket;

namespace mx::slsk {

class SlskSource;
class UploadQueue;

using LinkCallback = std::function<void(PeerLink *link, const QString &why)>;   // link null: why not

// So many at once, then one every `everyMs`. The defaults are for our searches, kept well below what the
// server takes (a client that asks much more often is shut out for half an hour).
class SearchPace {
public:
    int burst = 10;
    qint64 everyMs = 10000;
    bool take(qint64 now);
    qint64 waitMs(qint64 now) const;
private:
    double tokens(qint64 now) const;
    double m_tokens = -1;
    qint64 m_at = 0;
};

class SoulseekPlugin : public mx::NetworkPlugin, public mx::ChatBackend {
    Q_OBJECT
public:
    explicit SoulseekPlugin(QObject *parent = nullptr);
    ~SoulseekPlugin() override;

    // ---- NetworkPlugin
    mx::Net net() const override { return mx::Net::Soulseek; }
    int capabilities() const override { return CanSearch | CanFetchRanges | CanServe | CanBrowse; }
    void init(const mx::PluginContext &ctx) override;
    void start() override;
    void stop() override;
    mx::NetworkStatus status() const override;
    QList<mx::ServerEntry> servers() const override;
    void connectServer(const QString &id) override;
    void disconnectServer(const QString &id) override;
    void search(const mx::SearchQuery &q) override;
    void cancelSearch(quint32 queryId) override;
    // [search-1] searchFull(): the no-op of NetworkPlugin. The server passes the search on once and the users'
    // answers simply arrive; nothing is asked again
    mx::RangeSource *openSource(const QString &downloadId, const mx::FileHashes &h, qint64 size,
                                const mx::SearchSource &src) override;
    void setSharedFiles(const QList<mx::SharedFile> &files) override;
    void browse(quint32 requestId, const mx::UserRef &u) override;
    void whois(const mx::UserRef &u) override;
    void cancelUpload(const QString &uploadId) override;
    bool startUploadNow(const QString &uploadId) override;
    bool setUploadPriority(const QString &uploadId, int priority) override;
    void setHotlist(const QList<mx::UserRef> &users) override;
    void setIgnored(const QList<mx::UserRef> &users) override;
    mx::UserRef localUser() const override;
    mx::PluginDiagnostics diagnostics() const override;
    QList<mx::MemoryUse> memoryUse() const override;   // [iss-11]
    void recheckConnectivity() override;
    void portMappingChanged(const mx::PortMapping &m) override;
    // [maps-1] slsk_map.cpp: the map of the network (mx/maps/soulseek_map.h)
    bool hasMap() const override { return true; }
    mx::NetworkMap networkMap() const override;
    QList<mx::MapCounter> mapCounters() const override;
    void forgetMapRuns() override;

    // ---- ChatBackend: private messages only
    void refreshRoomList() override {}
    QList<mx::ChatRoomInfo> roomList() const override { return {}; }
    void joinRoom(const QString &) override {}
    void leaveRoom(const QString &) override {}
    QList<mx::ChatUser> roomUsers(const QString &) const override { return {}; }
    void sendRoomMessage(const QString &, const QString &, mx::ChatKind) override {}
    void sendPrivateMessage(const mx::UserRef &to, const QString &text) override;
    void setTopic(const QString &, const QString &) override {}
    QObject *chatEvents() override { return &m_chat; }

    // ---- for the source, the uploads and the tests
    const mx::PluginContext &ctx() const { return m_ctx; }
    bool loggedIn() const { return m_login == LoggedIn; }
    QString userName() const { return m_user; }
    quint16 port() const { return m_port; }
    quint16 obfuscatedPort() const { return m_obfPort; }
    const ShareIndex &shares() const { return *m_shares; }
    bool isIgnored(const QString &user) const { return m_ignored.contains(user); }
    void withPeer(const QString &user, char type, QObject *ctx, const LinkCallback &cb);
    PeerLink *existingPeer(const QString &user) const;   // the open 'P' connection, or null; always really that user's
    void reply(PeerLink *l, quint32 code, const QByteArray &body);   // nothing more for somebody who does not read
    void sendServer(quint32 code, const QByteArray &body = QByteArray());
    void sourceGone(SlskSource *s) { m_sources.removeAll(s); }
    void reportUpload(const mx::TransferInfo &t) { emit uploadChanged(t); }
    void reportUploadFinished(const QString &id) { emit uploadFinished(id); }
    // [share-gnut] what is counted about sharing (slsk_trace.h); the uploads tell theirs
    ShareCountsTrace shareCountsTrace() const { return m_countsTrace; }
    FileTrace fileTrace(const QString &localPath) const { return m_fileTraces.value(localPath); }
    AnswerStats answerStats() const { return m_answerStats; }
    mx::PublishInfo publishInfo(const mx::SharedFile &f) const override;   // [share-gnut] slsk_search.cpp
    void noteUploadStarted(const mx::SharedFile &f, qint64 from);
    void noteUploadBytes(const mx::SharedFile &f, qint64 n);
    void noteUploadEnded(const mx::SharedFile &f, bool completed, const QString &how, qint64 sent, qint64 ms);
    void logAnswerSummary();       // once a minute while something changed; the tests call it
    void account(bool up, qint64 wire, bool transfer = false);
    UploadQueue *uploads() const { return m_uploads; }
    QTcpSocket *newSocket(QString *why);
    // Tests: shorter waits. reconnectBaseMs = first pause before another login attempt
    struct Timing {
        int reconnectBaseMs = 15000;
        int steadyMs = 5 * 60000;      // a login that held this long: the next loss starts with the short pause again
        int peerTimeoutMs = 25000;
        int queueAskMs = 120000;       // ask for our place in a remote queue
        int queueFirstAskMs = 4000;
        int searchMs = 25000;          // a search is done this long after it was sent
        int requeueMs = 20000;
        int addressMs = 10 * 60000;    // how long the server's address of a user counts
        int candidateMs = 60000;       // a possible parent that says nothing
        int parentMs = 5 * 60000;      // our parent, gone silent (it sends searches all the time)
        // [share-gnut] an upload slot that moves nothing is given back (UploadQueue::tick says why these)
        int slotAnswerMs = 30000;      // the answer to a TransferRequest, the offset on the file connection
        int slotStallMs = 60000;       // no byte taken by the downloader
    } timing;
    SearchPace pace;
    SearchPace checkPace;                          // questions "who is this?" strangers can cause
    // how the download of `source` fared; tests and the log
    int linkCount() const { return int(m_links.size()); }
    qint64 unsentBytes() const;                    // what waits to go out on all connections to users
    quint32 testLan = 0;                           // tests: a /24 (ip >> 8) that counts as a local network

private:
    enum LoginState { LoggedOut, NeedsAccount, WaitingRetry, Connecting, LoggingIn, LoggedIn, Refused, Kicked };

    // slsk_plugin.cpp
    QString setting(const QString &key) const;
    void login();                                  // connects (listeners first)
    bool accountConfirmed() const;                 // the user pressed Log In for exactly this account and server
    // [share-gnut] `reconnect`: a new login follows by itself (login() itself, a retry): the upload queue stays
    void logout(LoginState next, const mx::TypedText &text, bool reconnect = false);
    void retryLater(const mx::TypedText &why, int baseMs = 0);
    void emitStatus();
    void log(const QString &t);
    bool listen();
    void tick();
    // slsk_server.cpp
    void onServerReadyRead();
    void onServerMessage(quint32 code, const QByteArray &d);
    void onLoginReply(const QByteArray &d);
    void sendPorts();
    void sendShareCounts();
    void tellBranch();                             // our place in the distributed network, when it changed
    void searchWanted(bool on);                    // take part in the distributed search (as a leaf) or not
    void tryParents(const QByteArray &d);
    void onParentMessage(PeerLink *l, quint32 code, const QByteArray &d);
    void dropParent(bool askAgain);
    // slsk_peers.cpp
    struct Address { quint32 ip = 0; quint16 port = 0; quint16 obfPort = 0; qint64 at = 0; bool failed = false; };   // at: the server said so
    // Somebody wants a connection to a user: tried directly and through the server at the same time
    struct Wait {
        QString user;
        char type = 'P';
        quint32 token = 0;
        qint64 at = 0;
        QPointer<PeerLink> direct;
        bool dialled = false, directFailed = false, indirectFailed = false, triedPlain = false;
        QList<QPair<QPointer<QObject>, LinkCallback>> who;
    };
    void onIncoming(QTcpServer *s, bool obfuscated);
    bool roomFor(quint32 ip);                      // for one more connection from this host
    bool spare(PeerLink *l) const;                 // may end for another one
    PeerLink *leaver(const QList<PeerLink *> &of, int mine, const std::function<quint32(PeerLink *)> &host, bool anyone = false) const;
    bool working(PeerLink *l) const;                // something waits on it: an answer, a list, a check
    QSet<PeerLink *> kept(const QList<PeerLink *> &of) const;   // what a user with a transfer running keeps
    bool lanIp(quint32 ip) const;
    bool listFits(const PeerLink *to, qint64 size) const;   // a list of our files for this user, now
    void addLink(PeerLink *l);
    void wireMessages(PeerLink *l);
    void onAddress(const QByteArray &d);
    void onConnectRequest(const QByteArray &d);    // somebody asks us (through the server) to connect
    void pumpPierces();
    void pumpSoon() { if (!m_pump.isActive()) m_pump.start(0); }
    void onPierceFailed(quint32 token);
    void dialDirect(Wait *w, const Address &a, bool obfuscated);
    void checkWait(Wait *w);
    void finishWait(Wait *w, PeerLink *l, const QString &why);
    void linkReady(PeerLink *l);                   // a 'P' / 'F' connection is usable
    // Is this really the user it says? `then` is called with the answer, at once when it is known
    using Then = std::function<void(bool yes)>;
    void verify(PeerLink *l, const Then &then, bool hasToken = false);
    bool isPartner(const QString &user) const;     // we download from or upload to this user
    bool sameAddress(quint32 peerIp, quint32 serverSays) const;
    void answerChecks(const QString &user, quint32 serverSays);
    void hold(PeerLink *l, quint32 code, const QByteArray &d);   // until verified, and our list is there
    void releaseHeld(PeerLink *l);
    void onPeerMessage(PeerLink *l, quint32 code, const QByteArray &d);
    void handleMessage(PeerLink *l, quint32 code, const QByteArray &d);
    void onFileLink(PeerLink *l);
    qint64 messageLimit(PeerLink *l, quint32 code) const;
    // slsk_search.cpp
    struct MapSearch { mx::MapRun run; int nothingFits = 0; };   // [maps-1]
    struct Search {
        mx::SearchQuery q;
        quint32 token = 0;
        quint64 number = 0;                        // in the order they were asked
        QString text;
        QStringList words;
        qint64 sentAt = -1;                        // -1: waits for its turn
        bool done = false;
        int hits = 0;
        bool cutSent = false;                      // [iss-2] "more exist" reported
        QSet<QString> seen;                        // who answered (user and address)
        QHash<quint32, int> perHost;               // results by address
        QList<mx::SearchHit> pending;
        std::shared_ptr<MapSearch> map;            // [maps-1] the record of its answers; null: a search the program made by itself
    };
    // [maps-1] slsk_map.cpp
    void mapSearchSent(Search *s);
    void mapAnswer(Search *s, const QString &user, const SearchResponse &a, int fits);
    void mapSearchEnded(Search *s);
    void mapSearchOfOther(const QString &user);
    mx::MapNode mapNode(const PeerLink *l, const QSet<QString> &partners) const;
    void sendDueSearches();
    void onSearchResponse(PeerLink *l, const QByteArray &d);
    void flushHits();
    void answerSearch(const QString &user, quint32 token, const QString &terms);
    void noteAnswer(const QStringList &files, int how);   // [share-gnut]
    void buildShares();                            // on the worker, only for a login
    // Work that takes a while: job() runs on our one worker thread, what it returns on this one (unless
    // the plugin is gone by then)
    void work(const std::function<std::function<void()>()> &job);
    void dropOnWorker(const std::shared_ptr<const ShareIndex> &old);
    bool browseAllowed(const QString &user) const;
    void onSharesResponse(const QString &user, const QByteArray &d);
    void onUserInfo(const QString &user, const QByteArray &d);
    void finishWhois(const QString &user, const QString &error);

    mx::PluginContext m_ctx;
    bool m_started = false;
    LoginState m_login = LoggedOut;
    mx::TypedText m_stateText;                           // what the user reads next to the network
    QString m_user, m_pass;                        // of the running login
    QString m_server;                              // host:port of it
    QTcpSocket *m_sock = nullptr;
    FrameReader m_in;
    QTimer m_retry, m_tick, m_loginTimer, m_pump;
    int m_failures = 0;
    qint64 m_lastPing = 0, m_loggedInAt = 0;
    quint32 m_ownIp = 0;
    QElapsedTimer m_clock;
    mx::NetworkStatus m_last;

    QTcpServer *m_listen = nullptr, *m_listenObf = nullptr;
    quint16 m_port = 0, m_obfPort = 0;
    QHash<int, int> m_mapped;                      // internal port -> external port
    mx::TypedText m_listenError;
    qint64 m_lastIncoming = -1;                    // a user reached our port (ms of m_clock)
    int m_incomingCount = 0, m_dialled = 0, m_dialledOk = 0;

    // connections to users
    QList<PeerLink *> m_links;
    QHash<QString, QPointer<PeerLink>> m_peers;    // 'P', one per user
    QHash<quint32, Wait *> m_waits;                // by our ConnectToPeer token
    QHash<QString, Address> m_addr;
    struct Pierce { QString user; char type; quint32 ip; quint16 port; quint32 token; qint64 at; bool wanted; };
    QList<Pierce> m_pierces;
    struct Check { QPointer<PeerLink> link; Then then; qint64 at; quint32 ip; };   // ip: also when it has hung up
    QMultiHash<QString, Check> m_checks;           // wait for the server's address of a user
    struct Held { QList<QPair<quint32, QByteArray>> messages; qint64 bytes = 0; };
    QHash<PeerLink *, Held> m_held;
    // What an address may make us ask the server, and whether it claimed another name (refused until then).
    // Kept longer than its connections
    struct Host { SearchPace ask; qint64 liarUntil = 0, seen = 0; };
    QHash<quint32, Host> m_hosts;
    void refuted(quint32 ip, const QString &user, quint32 serverSays);
    QSet<QString> m_lanRefused;                    // users a local address stood for
    bool m_hidden = false;                         // a router shows its own address for everybody who connects
    SearchPace m_replyPace, m_answerPace;          // what strangers can make us send to the server

    // distributed search
    QPointer<PeerLink> m_parent;
    struct Candidate { int level = -1; QString root; qint64 at = 0; };
    QHash<PeerLink *, Candidate> m_candidates;     // possible parents
    int m_level = 0, m_toldLevel = -1;             // our place: wanted, and told to the server
    QString m_root, m_toldRoot;
    qint64 m_toldAt = -100000;
    int m_parentSearches = 0;                      // in this second
    bool m_wantSearches = false;
    QStringList m_excluded;
    int m_answering = 0;
    int m_answeredSearches = 0;   // [res-1] searches of others answered with our files since the last tick (the "spm" figure)
    // [share-gnut] slsk_trace.h; kept apart from m_answeredSearches (the title's figure)
    ShareCountsTrace m_countsTrace;
    quint32 m_countsLogged[2] = {0xffffffffu, 0xffffffffu};
    QHash<QString, FileTrace> m_fileTraces;        // by local path, files shared now
    AnswerStats m_answerStats, m_answerStatsLogged;
    qint64 m_answerLoggedAt = 0;

    // our searches
    QHash<quint32, std::shared_ptr<Search>> m_searches;    // by token
    quint64 m_searchNumber = 0;
    QTimer m_flush;
    qint64 m_wishlistMs = 720000, m_lastWishlist = -1;

    QList<SlskSource *> m_sources;
    QList<mx::SharedFile> m_shared;                // as the core gave it
    QSet<QString> m_goneNow;                       // [net-611] paths that left with the last list (until it is built)
public:
    bool goneNow(const QString &path) const { return m_goneNow.contains(path); }
    bool sharesReady() const { return m_sharesReady; }   // (tests) the list in use answers searches and browses
private:
    QStringList m_sharedRoots;                     // [share-gnut] the shared folders, when it gave them
    std::shared_ptr<const ShareIndex> m_shares = std::make_shared<ShareIndex>();   // never null, never changed
    bool m_sharesReady = false, m_sharesDirty = true, m_sharesBuilding = false;
    QByteArray m_sharesMessage;                    // built when somebody browses
    QThreadPool m_work;                            // one thread
    UploadQueue *m_uploads = nullptr;
    QSet<QString> m_ignored, m_hotlist;
    struct Browse { quint32 id; mx::UserRef user; qint64 at; };
    QList<Browse> m_browses;
    struct Whois { mx::UserRef user; QVariantMap info; qint64 at; bool stats = false, details = false; };
    QHash<QString, Whois> m_whois;
    mx::ChatEvents m_chat;
    // [maps-1] slsk_map.cpp
    QList<std::shared_ptr<MapSearch>> m_mapSearches;   // the user's last ones, the newest first
    qint64 m_mapLoginAt = 0;                       // ms since 1970
    qint64 m_mapFromServerAt = -1;                 // the server itself sent a search of somebody (ms of m_clock)
    qint64 m_mapPassed = 0;                        // searches of others that came in: counted, nothing else
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};

} // namespace mx::slsk

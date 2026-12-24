// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: interfaces between the core engine and the network plugins.
// Each protocol module (src/net/<name>) provides one NetworkPlugin per mx::Net value it handles.
// Threading: the plugin facade lives on the main thread; all methods are called there and all
// signals are emitted there. Internally a plugin may use its own threads / async sockets, but it
// must never block the caller for more than a few milliseconds.
// Owner: coordinator. Additive changes only.
#pragma once

#include <functional>
#include <memory>
#include <QtCore/QBitArray>
#include <QtCore/QMap>
#include <QtCore/QObject>
#include <QtCore/QPair>
#include "mx/folder_nets.h"
#include "mx/diagnostics.h"
#include "mx/services.h"
#include "mx/types.h"
#include "mx/ui_text.h"

class QIODevice;
class QHostAddress;

namespace mx {

class RangeSource;
class RateLimiter;
class UploadSlots;
class HashGate;
class I2p;
class ProfileClock;
enum class I2pMode : int;

// ---------------------------------------------------------------- what the core gives a plugin
class LibraryAccess {                       // read access to shared (and partially downloaded) files
public:
    virtual ~LibraryAccess() = default;
    virtual QList<SharedFile> sharedFiles() const = 0;
    // Find a shared file by any hash. Returns false if unknown.
    virtual bool findByHash(const FileHashes &h, SharedFile *out) const = 0;
    // Thread-safe positional read of a shared file (or of the verified part of a running
    // download). Returns the bytes read (may be short / empty if the range is not available).
    virtual QByteArray read(const FileHashes &h, qint64 offset, qint64 length) = 0;
    // Hash sets for serving (eD2k part hashes, AICH, TTH leaves), computed by the library hasher.
    // [up-1] Only sets that are known to be right: the library's (hashed over the complete file) or,
    // for a running download, the trusted set its own parts are checked against. Never a set
    // computed over a partial file, never a provisional one.
    virtual QList<QByteArray> ed2kPartHashes(const FileHashes &h) const = 0;
    // [aich-615] the AICH hash of every part of a complete shared file, as the library hasher computed them over the
    // whole file (empty: not known, or a running download). Thread-safe like read()
    virtual QList<QByteArray> aichPartHashes(const FileHashes &h) const { Q_UNUSED(h) return {}; }
    // [added by up-1] true when h names a file that is still downloading and is served from its
    // verified part: *have = the byte ranges [first, second) that read() delivers now. false = a
    // complete shared file (every range) or not known. Thread-safe like read().
    virtual bool partialRanges(const FileHashes &h, QList<QPair<qint64, qint64>> *have) const
    { Q_UNUSED(h) Q_UNUSED(have) return false; }
    // [share-ed2k] round 2 the downloads read() serves verified data of now (running, paused or queued): name,
    // size, hashes, the part file's path. For networks that list such files (eMule's shared part files).
    virtual QList<SharedFile> partialShares() const { return {}; }
    // [lt-1] who reads shared files in the background asks it between two blocks (mx/hash_gate.h): the user's
    // pause and speed limit, giving way to downloads and checks. null (tests, demo): nothing to ask.
    virtual std::shared_ptr<HashGate> hashGate() const { return {}; }
    // [added by share-gnut] the shared folders the files are under (absolute, '/' separators: the user's
    // folders, and the incoming folder while completed downloads are shared). A network that names a file by
    // its place below its shared folder (Soulseek, as other Soulseek programs do) needs them. Empty: not known.
    virtual QStringList sharedFolderPaths() const { return {}; }
    // [net-611] each network gets a view of the library that gives it only what it may offer: the files of folders not
    // switched off for it (mx/folder_nets.h), every call above included. offHere: the library shares this content,
    // only not on this network (its folder is switched off here): the words an ended upload gets. The whole library:
    // false
    virtual bool offHere(const FileHashes &h) const { Q_UNUSED(h) return false; }
    // [audit-611] a network may forget what it keeps for files that are not shared any more and that it cannot tell
    // by a place: the library went over every folder, and none was unreadable then (or the newest such folder is so
    // for 90 days). false: not known (a network then forgets nothing of the kind)
    virtual bool scanComplete() const { return false; }
    // [audit-611] the shared files whose folder is away (offline, mx/offline_files.h), and the files missing below a
    // shared folder that is there (it may hold a drive that is not mounted now), with their hashes: a network keeps
    // what it has for them up to 90 days
    virtual QList<SharedFile> awayFiles() const { return {}; }
    // [net-611] G4 the networks switched off per folder (mx/folder_nets.h), for a network that judges paths the library
    // does not list (BitTorrent: every file of a torrent, shared or not). Empty: none, or not known
    virtual FolderNets folderNets() const { return {}; }
    // [mine-614b] a file a running download of OctoMX holds from the networks while it may write into it (the library
    // calls it busy, and a moment after it let go until the library lists it again; one a delete is to take is not
    // held, it goes): out of the list for that reason, not unshared by the user. Only a file the user's rules share (its
    // folder, the types, not unshared): one the user took out meanwhile is not held. A path as the download spells it;
    // main thread
    virtual bool heldForDownload(const QString &path) const { Q_UNUSED(path) return false; }
};

struct PluginContext {
    Settings      *settings = nullptr;
    LibraryAccess *library = nullptr;
    RateLimiter   *limiter = nullptr;       // shared up/down token buckets for non-libtorrent traffic
    QString        profileDir;              // <profile>
    QString        dataDir;                 // <profile>/<net>, plugin-private persistent state
                                            // (known nodes, server lists, keys). Create on demand.
    QString        screenName;
    QString        clientName;              // "OctoMX"
    QString        clientVersion;           // MX_VERSION_STRING
    // [diag-1] true: the core's shared port mapper (UPnP / NAT-PMP) forwards every port a plugin
    // lists in diagnostics().bindings with mapByCore, so the plugin must not map ports itself
    // (libtorrent / librats mapping off). false (tests, old cores): plugins map as before.
    bool           coreMapsPorts = false;
    // [net-3] the shared upload slots (transfers/maxUploads as one total over the OctoMX network, eD2k
    // and Gnutella; mx/upload_slots.h). null (tests, old cores): each network counts its own.
    UploadSlots   *uploadSlots = nullptr;
    // [i2p-1] the I2P router (mx/i2p.h). null (tests, old cores): no I2P
    I2p           *i2p = nullptr;
    // [audit-611] the clock of the profile (mx/profile_clock.h): times that end something after a while (a file away
    // for 90 days, a record not written for 30 days) are counted on it. null (tests, old cores): the wall clock
    const ProfileClock *profileClock = nullptr;
};

// ---------------------------------------------------------------- diagnostics [added by diag-1]
// One listening socket of a plugin.
struct PortBinding {
    QString proto;                 // "TCP" or "UDP"
    int     port = 0;              // the port in use (or the one wanted, when binding failed)
    bool    ok = false;
    ShownText error;               // the OS error text when binding failed ([lang-1] review 3: typed, ShownText below too)
    QString purpose;               // "peers", "DHT and uTP", "Kad and client UDP", ...
    bool    mapByCore = true;      // forward it with the core's port mapper (connection/upnp, natpmp)
};
// A port mapping on the router (made by the core's mapper, or by a plugin that maps itself).
struct PortMapping {
    enum Result { Pending = 0, Mapped, Failed, Off, Removed };
    Net     net = Net::Unknown;    // the network the port belongs to
    QString proto;                 // "TCP" / "UDP"
    int     internalPort = 0;
    int     externalPort = 0;      // when Mapped (may differ from internalPort)
    QString method;                // "UPnP", "NAT-PMP", "" (none)
    Result  result = Pending;
    ShownText error;               // router's answer ("500 Internal Server Error", "no answer", ...); [lang-1] review 3: typed
    QDateTime when;                // last attempt / success
    QDateTime expires;             // lease end (invalid = permanent / unknown)
};
enum class Reach : int { Unknown = 0, Yes, No };
// What a plugin knows about its own connectivity (cheap, cached; called on the main thread).
struct PluginDiagnostics {
    bool    valid = false;         // false = the plugin reports nothing (defaults)
    QList<PortBinding> bindings;
    QList<PortMapping> ownMappings;   // mappings the plugin made itself (when !coreMapsPorts)
    Reach   tcpIn = Reach::Unknown;   // reachable from the internet over TCP / UDP
    ShownText tcpEvidence;            // "eD2k server assigned a HighID", "12 incoming peer connections"
    Reach   udpIn = Reach::Unknown;
    ShownText udpEvidence;
    QString externalAddress;          // our public address as this network sees it
    ShownText externalSeenBy;         // "eD2k server eMule Sunrise", "DHT", "tracker"
    int     externalUdpPort = 0;      // the UDP port others see (Kad), 0 = unknown
    QStringList hosts;                // host names this network depends on (DNS check)
    int     dhtNodes = -1;            // DHT / Kad routing table size (-1 = not a DHT network)
    int     dhtReplies = -1;          // DHT / Kad answers received so far (-1 = unknown)
    int     connectAttempts = -1;     // outgoing TCP connection attempts (session) and ...
    int     connectOk = -1;           // ... how many of them connected
    int     incomingConnections = -1; // incoming connections in the last 15 min (-1 = unknown)
    QList<DiagItem> items;            // network-specific extra checks
};
// Overlay "probe my ports": one port the requester wants tested and the helper's answer.
struct PortProbe {
    QString proto;                 // "TCP" / "UDP"
    int     port = 0;
    QString kind;                  // UDP: "dht" (the helper sends a DHT ping and waits for the
                                   // answer), else a datagram the requester must see
    Reach   reach = Reach::Unknown;
    QString helper;                // who tested ("OctoMX user Name_12345")
    QString error;
};



// Shared token-bucket limiter (implemented in src/core). Thread-safe.
class RateLimiter {
public:
    virtual ~RateLimiter() = default;
    enum Dir { Down = 0, Up = 1 };
    // Ask to move `bytes`; returns how many may be moved right now (0..bytes). Unlimited → bytes.
    virtual qint64 acquire(Dir d, qint64 bytes) = 0;
    // Account bytes moved (for the bandwidth graph), whether or not limited.
    virtual void account(Dir d, Net net, qint64 bytes) = 0;
    virtual int limitBps(Dir d) const = 0;  // 0 = unlimited
    // [added by core] The rate this network may use right now (0 = unlimited). For BitTorrent it is
    // its share of the global limit ([bw-2] recomputed every 100 ms, see src/core/rate_limiter.h);
    // the BitTorrent plugin polls it several times a second and applies it to libtorrent.
    virtual int budgetBps(Dir d, Net net) const { Q_UNUSED(net) return limitBps(d); }
    // [added by glue-3] Bandwidth graph accounting with a payload split. wireBytes = everything this
    // network moved (file data + protocol: handshakes, queries, DHT/Kad/tracker packets, headers);
    // payloadBytes = the file-data part of it. Payload may also be reported later with wireBytes = 0
    // for bytes already accounted as wire (e.g. once a packet is parsed). account(d, net, n) is the same as
    // accountTraffic(d, net, n, 0): "traffic of unknown kind" (counted in the totals only).
    virtual void accountTraffic(Dir d, Net net, qint64 wireBytes, qint64 payloadBytes)
    { Q_UNUSED(payloadBytes) account(d, net, wireBytes); }
    // [bw-1] One shared budget: the core charges every accounted wire byte that did not pass
    // acquire() (BitTorrent, Kad / UDP packets, protocol messages) to the same buckets, so the total
    // of all networks stays within the limit. BitTorrent's budgetBps() is its fair share of the
    // global limit (all of it while the others do not want more).
    // LAN peers are exempt unless bandwidth/limitLan: a plugin asks exempt(peer) as it moves data
    // (cheap, so a change of the setting applies at once); for an exempt peer it skips acquire() and
    // accounts with accountExempt() (counted in the graph, not charged to the budget).
    // [bw-2] accountExempt() is also for search and discovery traffic of every network (servers,
    // DHT, trackers, queries and their answers, overlay control): the limits are for file transfers
    // only, so this traffic is never slowed down and never charged; it is counted for the graph.
    virtual bool exempt(const QHostAddress &peer) const { Q_UNUSED(peer) return false; }
    virtual void accountExempt(Dir d, Net net, qint64 wireBytes, qint64 payloadBytes)
    { accountTraffic(d, net, wireBytes, payloadBytes); }
    // [bw-2] acquire() for one network: the core shares the limit fairly between the networks that
    // want more than they get (each gets its share while another one waits; what one does not use,
    // the others may take). A plugin that moves file data calls this one; acquire() is the same for
    // an unknown network.
    virtual qint64 acquireFor(Dir d, Net net, qint64 bytes) { Q_UNUSED(net) return acquire(d, bytes); }
    // [bw-2] a network that limits itself (libtorrent) tells how many bytes wait for its budget right
    // now; when that is more than it gets in a moment, it counts as wanting more (as a refused
    // acquireFor() does), so it gets an equal share
    virtual void reportWaiting(Dir d, Net net, qint64 bytes) { Q_UNUSED(d) Q_UNUSED(net) Q_UNUSED(bytes) }
    // [limit-616] acquireFor() for one upload (or download) of a network: `flow` names it (any pointer that stays the
    // same while it runs, e.g. its connection). The core shares the limit among the flows that want more than they get,
    // whatever their network (each gets an equal part; one whose client cannot take its part keeps what it uses and
    // the rest goes to the others), not among the networks
    virtual qint64 acquireFlow(Dir d, Net net, const void *flow, qint64 bytes) { Q_UNUSED(flow) return acquireFor(d, net, bytes); }
    // [limit-616] a network that limits itself (libtorrent) tells how many of its peers take data now: each counts as
    // one flow of acquireFlow() while it wants more. A report holds 2 s
    virtual void reportFlows(Dir d, Net net, int flows) { Q_UNUSED(d) Q_UNUSED(net) Q_UNUSED(flows) }
    // [limit-616] r2 the flows of every network but `except` that want more than they get now (last share computation;
    // 0: no limit). eD2k counts them before it opens a slot (a minimum rate per upload, whatever its network)
    virtual int wantingFlows(Dir d, Net except) const { Q_UNUSED(d) Q_UNUSED(except) return 0; }
    // [limit-616] r2 a flow's part of the limit now (bytes/s; 0: none, or no limit), for the log lines
    virtual int flowShareBps(Dir d, Net net, const void *flow) const { Q_UNUSED(d) Q_UNUSED(net) Q_UNUSED(flow) return 0; }
    // [limit-616] how many networks moved upload data through the upload limit in the last 10 s (0: no limit, or not
    // known): a plugin writes its upload log line only while two or more share the limit
    virtual int uploadNetworks() const { return 0; }
};

// ---------------------------------------------------------------- a source of byte ranges
// One remote place that can deliver arbitrary byte ranges of ONE file (an eD2k peer, a Gnutella
// host, an HTTP URL, an overlay peer). Created by NetworkPlugin::openSource(), owned and driven by
// the core download engine, which splits the file's missing ranges among all sources.
// BitTorrent peers are NOT RangeSources: libtorrent drives them itself (see TorrentBackend).
class RangeSource : public QObject {
    Q_OBJECT
public:
    enum State { Idle = 0, Connecting, Queued, Ready, Busy, Failed, Closed };
    Q_ENUM(State)
    using QObject::QObject;
    // [ed3k-1] extra "fileSize" (qint64), from the ed3k plugin's sources only: the size the remote says it
    // has the file at (its FileStatus), the download's size or another. The engine reads it of sources it
    // opened through the plugin of Net::Ed3k only (Download::noteSize). And "sizeProven" (qint64): the plugin
    // checked the file's final block under its root with that size (Protocol.md 12.3)
    virtual SearchSource descriptor() const = 0;
    virtual State state() const = 0;
    virtual QString stateText() const = 0;          // "Remotely Queued (17)", "Connecting..."
    // [lang-1] review 3: the same with its values typed (mx/typed_text.h); a source that builds its text as a
    // TypedText gives it here, else the text is one of ours read as a whole
    virtual TypedText stateTyped() const { return TypedText::untyped(stateText()); }
    virtual QString clientName() const { return QString(); }
    // Ranges [first, second) the remote has. Empty list while unknown; a single {0,size} = complete; one empty range
    // (nothingAvailable(), as {size,size}) = known, nothing now. [ed3k2-604] An empty list is read as the whole file.
    virtual QList<QPair<qint64, qint64>> available() const = 0;
    static QList<QPair<qint64, qint64>> nothingAvailable(qint64 size) { return {qMakePair(size, size)}; }
    // [up-1] A request that fails with this error asked for a range the remote does not hold (any
    // more): not a fault of the source; the engine asks again where available() says it can.
    static QString rangeNotAvailableError() { return MX_TR("Range not available"); }
    virtual qint64 preferredRequestSize() const { return 256 * 1024; }   // eD2k: multiples of 180 kB
    virtual int maxPendingRequests() const { return 1; }
    // [slsk-1] A remote that sends the file from one offset to its end, in one go, and knows no ranges
    // (Soulseek): forwardOnly(). The first request sets the offset; each later one must lie at or after
    // streamPosition() (file offset; -1 = nothing requested yet), what lies between is received and
    // thrown away. The engine keeps such a source on one run of missing bytes as long as it can.
    virtual bool forwardOnly() const { return false; }
    virtual qint64 streamPosition() const { return -1; }
    virtual void open() = 0;                        // connect / handshake / get into the queue
    // Only called in state Ready/Busy and with at most maxPendingRequests() outstanding.
    virtual void request(qint64 offset, qint64 length) = 0;
    virtual void cancelRequests() = 0;
    virtual void close() = 0;                       // then deleteLater() by the engine
    // [added by up-1] Why the engine stops using this source, said just before close() so a network
    // that can tell the uploader does (the OctoMX overlay's get_close reason). code: "done" (the
    // download is complete), "paused", "cancelled", "quit", "banned" (text = the reason shown to the
    // user), "queue" ([ed3k-1] it left the uploader's queue by Auto Enter Queue and opens the source
    // again only after Auto Find Sources minutes; text as shown), "dropped" (any other: slow, failing,
    // not needed now). A network whose uploaders know no "queue" tells them "dropped".
    virtual void setCloseReason(const QString &code, const QString &text) { Q_UNUSED(code) Q_UNUSED(text) }
    // [aich-616] eD2k AICH recovery of a 9 728 000-byte part that failed its check. canAskAichRecovery: this source can
    // be asked now for the recovery data of a part under that AICH root (the remote supports AICH, said that root for
    // the file, is connected, and no such ask of ours is pending). askAichRecovery: ask it (false: not sent). The
    // answer comes as hashSetReceived(aichRecoveryKind(), part, entries), each entry 24 bytes: the identifier
    // (4 bytes, big-endian) and the 20-byte SHA-1, as the remote sent them (not checked here: the engine checks them
    // against the root it trusts); an empty list: the remote has none, refused, the answer did not fit the ask, or no
    // answer came in time. Other networks: never asked.
    virtual bool canAskAichRecovery(const QByteArray &root) const { Q_UNUSED(root) return false; }
    virtual bool askAichRecovery(qint64 part, const QByteArray &root) { Q_UNUSED(part) Q_UNUSED(root) return false; }
    // [aich-616] r2 this source said `root` for the file, connected now or not (so it may be asked once it is)
    virtual bool aichRootSaid(const QByteArray &root) const { Q_UNUSED(root) return false; }
    static QString aichRecoveryKind() { return QStringLiteral("aich-recovery"); }
    // [ed3k-1] the codes a plugin acts on, shared with the engine
    static QString closeBanned() { return QStringLiteral("banned"); }
    static QString closePaused() { return QStringLiteral("paused"); }
    static QString closeCancelled() { return QStringLiteral("cancelled"); }
    static QString closeLeftQueue() { return QStringLiteral("queue"); }
signals:
    void stateChanged();
    void availabilityChanged();
    // Payload; chunks of one request arrive in order and are contiguous.
    void data(qint64 offset, const QByteArray &bytes);
    void requestFinished(qint64 offset, qint64 length, bool ok, const QString &error);
    // [engine-3] Verification data THIS remote sent for the file (same kinds as
    // NetworkPlugin::hashSetLearned: "ed2k-parts", "tth-leaves" + unitSize, "aich-leaves").
    // Attributed to the source: the engine checks it against the trusted identity, uses a set
    // that reduces to no trusted hash only provisionally and bans the source if it proves wrong.
    void hashSetReceived(const QString &kind, qint64 unitSize, const QList<QByteArray> &hashes);
};

// ---------------------------------------------------------------- the plugin
class NetworkPlugin : public QObject {
    Q_OBJECT
public:
    enum Capability {
        CanSearch      = 0x01,   // keyword search
        CanFindSources = 0x02,   // locate sources for a known hash
        CanFetchRanges = 0x04,   // openSource() works
        CanServe       = 0x08,   // uploads shared files to others
        CanBrowse      = 0x10,
        CanChat        = 0x20,
        CanHashLinks   = 0x40,   // cross-network hash registry
    };
    using QObject::QObject;
    virtual Net net() const = 0;
    virtual int capabilities() const = 0;
    virtual void init(const PluginContext &ctx) = 0;   // once, before start(); load persisted state
    virtual void start() = 0;                          // go online (async)
    virtual void stop() = 0;                           // go offline, persist nodes/servers; fast
    virtual NetworkStatus status() const = 0;
    // [safe-1] the safe quit, before stop(): stop transferring and start saving what stop() saves
    // (BitTorrent: every torrent's resume data, after its files were synced) without blocking;
    // savePending() says whether that still runs. closeNow = the user does not want to wait: stop()
    // keeps its waits short. Defaults: nothing to prepare.
    virtual void prepareStop(bool closeNow) { Q_UNUSED(closeNow) }
    virtual bool savePending() const { return false; }

    // --- servers / nodes list (optional)
    virtual QList<ServerEntry> servers() const { return {}; }
    virtual void addServer(const QString &address, const QString &name) { Q_UNUSED(address) Q_UNUSED(name) }
    virtual void removeServer(const QString &id) { Q_UNUSED(id) }
    virtual void connectServer(const QString &id) { Q_UNUSED(id) }
    virtual void disconnectServer(const QString &id) { Q_UNUSED(id) }

    // --- keyword search (CanSearch)
    virtual void search(const SearchQuery &q) { Q_UNUSED(q) }      // → searchHits*, searchDone
    virtual void cancelSearch(quint32 queryId) { Q_UNUSED(queryId) }
    // [search-1] the search's list is full (search/maxResults rows across all networks): ask for no more results
    // (no next page, no further server or node, no widening). The search stays open: what is already on its way
    // still arrives and adds sources to the rows there are. Called once per search; a network whose answers
    // simply arrive keeps this no-op.
    virtual void searchFull(quint32 queryId) { Q_UNUSED(queryId) }

    // --- sources for a running download (CanFindSources). The plugin keeps looking (periodic
    // re-asks) until stopFindSources(). It may also learn more hashes of the same file.
    virtual void findSources(const QString &downloadId, const FileHashes &h, qint64 size,
                             const QString &name) { Q_UNUSED(downloadId) Q_UNUSED(h) Q_UNUSED(size) Q_UNUSED(name) }
    virtual void stopFindSources(const QString &downloadId) { Q_UNUSED(downloadId) }

    // --- byte-range transfer (CanFetchRanges). Returns nullptr if the source is not usable.
    virtual RangeSource *openSource(const QString &downloadId, const FileHashes &h, qint64 size,
                                    const SearchSource &src) { Q_UNUSED(downloadId) Q_UNUSED(h) Q_UNUSED(size) Q_UNUSED(src) return nullptr; }

    // --- serving (CanServe): the library changed; (re)publish. Data is read via ctx.library.
    virtual void setSharedFiles(const QList<SharedFile> &files) { Q_UNUSED(files) }
    // [iss-15] #41 whether this shared file is offered on this network now (the Network column of a finished
    // download). eD2k: offered to the server we are logged in to; Kad: its source publish was acknowledged and
    // has not expired. Default: every file it shares (while connected).
    virtual bool fileOffered(const SharedFile &f) const { Q_UNUSED(f) return true; }
    // [pubview] where this shared file stands on this network (mx/publish_info.h): the plugin's own knowledge only.
    // The core asks it only for a file that is hashed, while the plugin runs and is connected (it fills Off,
    // NotHashed, NoEd2kHash and the like itself), on the window's thread, for the files on the screen: answer
    // from what is in memory, without I/O and without a pass over all files. Default: InOurList when
    // fileOffered() says so (that is all a plugin without a record can say), else NotKnown.
    virtual PublishInfo publishInfo(const SharedFile &f) const
    {
        return PublishInfo::make(net(), fileOffered(f) ? PublishState::InOurList : PublishState::NotKnown);
    }

    // --- hash links (CanHashLinks): "which other hashes does the file with these hashes have?"
    virtual void lookupHashLinks(const FileHashes &known, qint64 size) { Q_UNUSED(known) Q_UNUSED(size) }
    virtual void publishHashLinks(const FileHashes &all, qint64 size, const QString &name) { Q_UNUSED(all) Q_UNUSED(size) Q_UNUSED(name) }

    // --- users (CanBrowse)
    virtual void browse(quint32 requestId, const UserRef &u) { Q_UNUSED(requestId) Q_UNUSED(u) }
    virtual void whois(const UserRef &u) { Q_UNUSED(u) }

    // --- uploads (CanServe) [added by core]: abort an upload reported via uploadChanged
    // (uploadId as reported by the plugin). The plugin then emits uploadFinished(uploadId).
    virtual void cancelUpload(const QString &uploadId) { Q_UNUSED(uploadId) }

    // --- [added by core, glue batch 1] generic hooks (the core cannot include plugin headers)
    // The user's hotlist (presence tracking, "hotlist only" privacy choices). The core calls it once
    // after start() and whenever the hotlist changes.
    virtual void setHotlist(const QList<UserRef> &users) { Q_UNUSED(users) }
    // [net-3] the user's ignore list (entries added by name only have id == name). The core calls it
    // once after start() and whenever the list changes. The OctoMX network gives an ignored user no
    // browse list, no whois details and no upload.
    virtual void setIgnored(const QList<UserRef> &users) { Q_UNUSED(users) }
    // [added by ovl-2] the local user as this network's other users see it (the OctoMX overlay: id = the
    // user key, name = "<screen name>_<5 digits from the key>"), invalid when the network has no own
    // user identity. The core takes the one screen name from it and recognises own rows by id.
    virtual UserRef localUser() const { return UserRef(); }
    // [i2p-1] the identity the user is known by openly. Differs from localUser() only while the OctoMX
    // network runs hidden (i2p/overlayMode "only"); the screen name other networks show comes from this one.
    virtual UserRef openUser() const { return localUser(); }
    // Lazily fetch the file list of a torrent bundle found by search (h.btih set). Plugins that can
    // answer emit bundleFiles(h, files) (possibly much later, or never); others ignore the call.
    virtual void requestBundleFiles(const FileHashes &h) { Q_UNUSED(h) }
    // [parent-files] the user asked for the file list of a torrent (SearchService::fetchTorrentFiles). A plugin answers
    // with bundleFiles(h, files) or torrentFilesAnswer(ask.token, ...); the default asks requestBundleFiles() for a
    // torrent with a v1 info hash. ask.swarm: the dear way may be taken too (BitTorrent: a metadata-only fetch).
    virtual void requestTorrentFiles(const TorrentFilesAsk &ask)
    {
        if (ask.hashes.btih.size() == 20) requestBundleFiles(ask.hashes);
    }
    // [parent-files] the asker went away: stop what runs only for this token
    virtual void cancelTorrentFiles(quint32 token) { Q_UNUSED(token) }

    // --- [added by glue-2] more generic hooks; every default keeps old plugins working.
    // Edit a server/node entry. Default: remove + add (when the address changed) or re-add.
    virtual bool editServer(const QString &id, const QString &address, const QString &name)
    {
        removeServer(id);
        addServer(address, name);
        return true;
    }
    // Import a server list file's bytes (eD2k server.met, possibly gzip'ed, or the network's own
    // text format). Returns the number of servers added/updated, -1 = not understood (the core then
    // tries its own server.met / "host:port" text parser and calls addServer() per entry).
    virtual int importServers(const QByteArray &data) { Q_UNUSED(data) return -1; }
    // Ping a source/user with the network's own mechanism. Return false if unsupported (the core
    // then measures the TCP connect time to the source's address); true = pingResult(token, ms)
    // follows (ms = -1 for no answer).
    virtual bool ping(quint32 token, const SearchSource &src) { Q_UNUSED(token) Q_UNUSED(src) return false; }
    // Uploads reported via uploadChanged: give a queued one a slot now / reorder it
    // (priority -1 low, 0 normal, 1 high). false = unsupported for this upload.
    virtual bool startUploadNow(const QString &uploadId) { Q_UNUSED(uploadId) return false; }
    virtual bool setUploadPriority(const QString &uploadId, int priority) { Q_UNUSED(uploadId) Q_UNUSED(priority) return false; }

    // --- [added by diag-1] connection diagnostics; every default keeps old plugins working
    virtual PluginDiagnostics diagnostics() const { return {}; }
    // "Test Now": re-run the network's own reachability checks where the protocol allows it
    // (Kad firewall check, eD2k reconnect for a new ID, ...). Results show in diagnostics().
    virtual void recheckConnectivity() {}
    // The core's port mapper made (or lost) a mapping for one of this plugin's bindings. A plugin
    // that announces its port (BitTorrent trackers / DHT) should announce externalPort.
    virtual void portMappingChanged(const PortMapping &m) { Q_UNUSED(m) }
    // Overlay only: ask OctoMX peers to connect back to our public address on these ports.
    // false = unsupported / no peer to ask; true = portProbeResult(token, ...) follows.
    virtual bool probePorts(quint32 token, const QList<PortProbe> &ports) { Q_UNUSED(token) Q_UNUSED(ports) return false; }
    // [iss-11] the big tables of this network (peers, sources, contacts, results, buffers): counts and
    // an estimate of their memory, cheap to call on the main thread every few minutes
    virtual QList<MemoryUse> memoryUse() const { return {}; }

    // --- [maps-1] the network's map (mx/network_map.h). Every default says: this network has none.
    virtual bool hasMap() const { return false; }
    virtual void setMapWatched(bool on) { Q_UNUSED(on) }       // somebody looks: record what is recorded only then
    virtual NetworkMap networkMap() const { return {}; }       // from memory, a few ms at most; sends nothing
    virtual QList<MapCounter> mapCounters() const { return {}; }   // at most 12, asked every 10 seconds
    virtual void forgetMapRuns() {}                            // the user cleared the search history

signals:
    void statusChanged(const mx::NetworkStatus &st);
    void serversChanged();
    void searchHits(quint32 queryId, const QList<mx::SearchHit> &hits);
    void searchDone(quint32 queryId);
    void mapReady();   // [maps-1] only from a plugin that gets its map later (BitTorrent's worker): networkMap() has it now
    // [iss-2] this search had more matches here than were delivered (see mx::SearchCut); may come
    // several times per search (later ones carry newer figures), also while the search is cancelled
    void searchCut(quint32 queryId, const mx::SearchCut &cut);
    void sourcesFound(const QString &downloadId, const QList<mx::SearchSource> &sources);
    // More hashes of the same file (e.g. AICH from an eD2k peer, TTH from a Gnutella hit).
    void hashesLearned(const QString &downloadId, const mx::FileHashes &more);
    // Verification data: kind = "ed2k-parts" (16-byte MD4 per 9 728 000-byte part),
    // "aich-leaves", "tth-leaves" (+ leaf size in `unitSize`).
    void hashSetLearned(const QString &downloadId, const QString &kind, qint64 unitSize,
                        const QList<QByteArray> &hashes);
    void hashLinksFound(const mx::FileHashes &known, const mx::FileHashes &all, qint64 size);
    // Uploads served by this plugin (isUpload = true; id unique per upload session).
    void uploadChanged(const mx::TransferInfo &upload);
    void uploadFinished(const QString &uploadId);
    void browseResults(quint32 requestId, const mx::UserRef &u, const QList<mx::BrowseEntry> &files, bool finished);
    void browseFailed(quint32 requestId, const mx::UserRef &u, const QString &reason);
    void whoisResult(const mx::UserRef &u, const QVariantMap &info);
    void logMessage(const QString &text);              // shown in the network log / status bar
    // [added by core] answer to requestBundleFiles(): the files of the bundle identified by h.btih
    void bundleFiles(const mx::FileHashes &h, const QList<mx::BundleFile> &files);
    // [parent-files] answer to requestTorrentFiles(): the files (failure empty; h.btih = the torrent's id as in
    // TorrentFilesAsk::id(), its name), or why this plugin cannot give them (files empty, failure in plain words)
    void torrentFilesAnswer(quint32 token, const mx::FileHashes &h, const QString &name, const QList<mx::BundleFile> &files,
                            const QString &failure);
    // [added by glue-2] a message from a server (MOTD, OP_SERVERMESSAGE), shown in "View Server Messages"
    void serverMessage(const QString &serverId, const QString &text);
    // [added by glue-2] answer to ping()
    void pingResult(quint32 token, int ms);
    // [added by glue-2] we answered/routed `count` incoming search requests (the "SPM" figure)
    void incomingSearches(int count);
    // [added by diag-1] answer to probePorts() (one entry per requested port; reach Unknown when
    // nobody could test it)
    void portProbeResult(quint32 token, const QList<mx::PortProbe> &results);
};

// ---------------------------------------------------------------- BitTorrent backend
// Implemented by the BitTorrent plugin (the same object also is-a NetworkPlugin). libtorrent owns
// the files of torrent-backed downloads and verifies every piece; the core engine can feed it
// bytes obtained from other networks through injectPiece().
struct TorrentFile { QString path; qint64 size = 0; qint64 offset = 0; int priority = 4; qint64 done = 0; };
// [after2] what libtorrent holds of a file that is to be dropped, for the check of the file on the disk before it is
// deleted: every byte of the file outside `parts` must be zero; each part (a piece the torrent has) must be on the disk
// as the torrent verified it: sha1 = the SHA-1 of the part's bytes (the v1 hash of a piece wholly inside the file; [frag-611]
// for the file's slice of a piece across its edge, the SHA-1 of that slice), bytes = the file's slice of a piece across
// its edge (read by libtorrent and checked against the piece's hash). known false: something could not be said
// (a v2-only torrent, a piece that could not be read): the file stays
struct TorrentContentPart {
    qint64     offset = 0, length = 0;   // in the file
    QByteArray sha1;                     // 20 bytes, or empty
    QByteArray bytes;                    // the expected bytes, or empty
    bool       written = false;          // [frag-611] blocks libtorrent wrote of a piece it does not have yet: not checked
};
struct TorrentFileContent {
    int  index = -1;
    bool known = false;
    QList<TorrentContentPart> parts;
    QVariantMap origin;   // [frag-611] the identity the worker noted when libtorrent had made the file (FileIdentity)
    QString at;           // [frag-611] where the file is when not under its name: set aside by a drop while it runs, and
                          // its name was taken meanwhile (another file there), so it could not be put back. Empty: its name
};

struct TorrentSnapshot {
    QString   id;                  // info-hash v1, 40 hex chars (lower case)
    QString   name;
    QString   savePath;
    QString   seededPath;          // [lt-1] a shared file seeded as a torrent: that file
    bool      hasMetadata = false;
    qint64    totalSize = 0;       // of wanted files
    qint64    totalDone = 0;
    int       pieceLength = 0;
    int       numPieces = 0;
    QBitArray have;                // per piece
    // [ui-i] per piece: in libtorrent's download queue with at least one block requested from a
    // peer or being written now (empty when paused / not reported)
    QBitArray downloading;
    QList<TorrentFile> files;
    TransferState state = TransferState::FindingSources;
    QString   statusText;
    QString   errorText;
    int       rateDownBps = 0, rateUpBps = 0;
    qint64    uploadedBytes = 0;             // payload sent to peers, ever (kept in the resume data)
    qint64    uploadedSession = 0;           // [ui-l] the part of it since the program started
    int       seeds = 0, peers = 0;          // connected
    int       seedsTotal = -1, peersTotal = -1; // swarm (scrape/DHT)
    QList<TransferSource> sources;           // connected peers (web seeds with net = Net::Http)
    // [engine-4] where the swarm's peers come from, one row each: the DHT, every tracker, PEX/LSD,
    // web seeds that are not connected. statusText in the original WinMX wording ("Working (12 seeds, 40 peers)",
    // "Waiting for Network Reply...", "Error: ..."); user.name = "DHT" / tracker host / seed host.
    // Empty from backends that do not report it (the engine then shows one summary row).
    QList<TransferSource> channels;
    bool      paused = false;
    bool      finished = false;
    QDateTime added;
    int       i2pMode = 0;                   // [i2p-1] int(mx::I2pMode)
    bool      ranOpenly = true;              // [i2p-1] it ran in the normal session once ([i2p-616] "only" asks first)
    // [ver-1] the checks TorrentBackend::recheck() asked for that have ended in this session (not the
    // check when the torrent was added), and the progress of the check running now (state Verifying),
    // 0 ... 1000000 (-1 = not reported)
    int       checksDone = 0;
    int       checkPpm = -1;
    // [iss-5] a finished torrent that does not seed: seedPaused = the user paused its seeding
    // (TorrentBackend::setSeedingPaused); notSeeding = why it does not seed otherwise, in plain words
    // ("the seed limit was reached", "no longer shared"); empty while it seeds (or may)
    bool      seedPaused = false;
    QString   notSeeding;
    // [iss-12] renamed by the user (TorrentBackend::renameTorrentFiles): `name` is the name on the disk now
    // (the top folder, or the file of a torrent of one file), origName the torrent's own name (what its
    // metadata, its magnet link and its peers say); empty when nothing was renamed. origPaths: the renamed
    // files (index -> the path the torrent gives it; files[i].path is where it is). renaming: a rename runs.
    QString   origName;
    // [after-files] files of a drop (TorrentBackend::dropFiles) that libtorrent has closed: the engine deletes those it may
    // (its rules, its disposer) and then calls dropFilesDone(); empty otherwise
    QList<int> dropReleased;
    QList<TorrentFileContent> dropContent;   // [after2] with dropReleased: what libtorrent holds of each of them
    bool dropRunning = false;   // [frag-611] a drop of files runs (until the shared pieces are written again)
    // [frag-611] a new value with every answer to dropFiles() (dropReleased, or empty: nothing goes now) and with a drop
    // a crash cut that the next start takes up (dropReleased without an ask): the engine handles each value once
    qint64 dropSerial = 0;
    QMap<int, QString> origPaths;
    bool      renaming = false;
    // [seed-611] noRow: it stays in the session without its row in Transfers (TorrentBackend::keepWithoutRow), seeded
    // for as long as its files are shared. isPrivate: the torrent's private flag. unsharedFile: a file of it that was
    // shared and left the list, which keeps the whole torrent from seeding (empty: none)
    bool      noRow = false;
    bool      isPrivate = false;
    QString   unsharedFile;
    // [net-611] a move of its files (moveStorage) that a stop cut, as the backend settled it at its start, until the
    // engine has taken it up (cutMoveSettled, or the move it asks for again). cutMoveTo: where the move went. With
    // nothing else: the backend moves it there again now (torrentStorageMoved follows). cutCopies: copies the move made
    // there of files that are still in the folder it left (each proven the move's own: absent before it began, made after
    // it by the system's birth time, of the torrent's size, no link), with their identities (mx::FileIdentity::toVariant,
    // same order): the engine deletes them by its rules and then asks for the move again. cutWithheld: files there that
    // may be the move's cut copies and cannot be proven its own: it stays where it is (cutWhy says why); the engine never
    // lets them be offered. A torrent that the backend took in the new folder is checked in full there before it counts
    // as finished. cutCopyFrom: for each copy the file in the folder it left (the engine deletes a copy only when its
    // content proves it: every block equal to that file's or zeros). cutWaiting: the drive of the folder it left is not
    // there: nothing is decided, it stays (paused) where it was until a later start, cutWithheld are never offered
    QString   cutMoveTo;
    QStringList cutCopies;
    QList<QVariantMap> cutCopyIds;
    QStringList cutCopyFrom;
    bool      cutWaiting = false;
    QStringList cutWithheld;
    QString   cutWhy;
};

// [diag-1] per-torrent connection counters for "why is this download slow" (cheap, cached).
struct TrackerDiag {
    QString host;
    QString url;
    bool    contacted = false;     // an announce was sent
    bool    working = false;       // the last announce succeeded
    bool    updating = false;      // an announce is in flight
    bool    dnsFailed = false;     // the host name did not resolve
    int     fails = 0;             // failures in a row
    int     peersReturned = -1;    // peers in the last reply (-1 = none yet)
    int     seeds = -1, leechers = -1;   // scrape
    QString error;
};
struct TorrentDiag {
    bool    valid = false;
    bool    hasMetadata = false;
    bool    paused = false;
    bool    queued = false;        // waiting for an active slot (bt/maxActiveDownloads)
    qint64  activeSec = 0;         // time running in this session
    int     knownPeers = -1;       // libtorrent's peer list size (connectable candidates)
    int     knownSeeds = -1;
    // where the candidates came from (sum of the answers: trackers / DHT / incoming / PEX)
    int     fromTrackers = 0, fromDht = 0, fromPex = 0, fromLsd = 0, fromIncoming = 0, fromOther = 0;
    int     connectAttempts = 0;   // outgoing connection attempts (session)
    int     connectedNow = 0;
    int     seedsConnected = 0;
    int     chokingUs = 0;         // connected peers that have something for us but keep us choked
    int     interesting = 0;       // connected peers that have pieces we want
    int     failedTimeout = 0, failedRefused = 0, failedHandshake = 0, failedBanned = 0, failedOther = 0;
    int     dhtLookups = 0;        // get_peers lookups finished
    int     dhtPeers = 0;          // peers they returned
    int     downBps = 0;
    int     slowPeers = 0;         // connected peers sending < 2 KB/s while we are interested
    int     dhtNodes = -1;         // the session's DHT routing table size
    bool    dhtEnabled = true;
    QList<TrackerDiag> trackers;
};

class TorrentBackend {
public:
    virtual ~TorrentBackend() = default;
    // uri: magnet link, or empty when torrentFile (raw .torrent bytes) is given. Returns the id
    // (info-hash hex) or an empty string + *error. Adding an existing torrent returns its id.
    virtual QString addTorrent(const QString &uri, const QByteArray &torrentFile, const QString &saveDir,
                               bool paused, const QList<int> &wantedFiles, QString *error) = 0;
    // [mine-612] the id addTorrent() would give a .torrent file of this computer (read, not added); empty when it cannot
    // be read as a torrent. *v1: of a hybrid torrent (v1 and v2) also its v1 hash in hex, by which a magnet link knows
    // it; else empty. The engine finds a row of the same torrent with them (a .torrent opened again)
    virtual QString torrentIdOfFile(const QString &path, QString *v1 = nullptr) const
    {
        Q_UNUSED(path)
        if (v1) v1->clear();
        return QString();
    }
    // [i2p-1] How a torrent uses I2P (I2pMode). addTorrentI2p() is addTorrent() with the mode known from
    // the start: an "Only" torrent never touches the open internet, also not for its metadata, and a link
    // to a .torrent on the web is refused for it. A backend without I2P refuses "Only".
    virtual QString addTorrentI2p(const QString &uri, const QByteArray &torrentFile, const QString &saveDir, bool paused,
                                  const QList<int> &wantedFiles, I2pMode mode, QString *error)
    {
        if (int(mode) == 2) {
            if (error) *error = MX_TR("I2P is not supported");
            return QString();
        }
        return addTorrent(uri, torrentFile, saveDir, paused, wantedFiles, error);
    }
    virtual I2pMode torrentI2pMode(const QString &id) const { Q_UNUSED(id) return I2pMode{}; }
    // Changes the mode of a torrent that is there (its data stays). false = unsupported.
    virtual bool setTorrentI2pMode(const QString &id, I2pMode mode) { Q_UNUSED(id) Q_UNUSED(mode) return false; }
    virtual void removeTorrent(const QString &id, bool deleteFiles) = 0;
    // [seed-611] the user removed the finished row of this torrent with its files kept: it stays in the session without a
    // row and seeds for as long as its files are shared (unsharing them stops it; a file gone or changed ends it). Kept
    // over a restart (TorrentSnapshot::noRow). takeRowBack: a row has it again (the sidecar goes, it is the row's
    // torrent as before). false = unsupported or not known
    virtual bool keepWithoutRow(const QString &id) { Q_UNUSED(id) return false; }
    virtual bool takeRowBack(const QString &id) { Q_UNUSED(id) return false; }
#define MX_BT_ROWLESS 1   // [seed-611] the two calls above exist (tests built against 6.10 too)
    // [seed-611] of the files `indexes` of torrent `id`: the ones on the disk under its save path that this torrent did not
    // make (frag-611's origin: none noted, or the file there now is another one). A row that takes up a torrent that went
    // on without its row never writes into such a file (Download::startTorrent). Unknown torrent: all that are there.
    // Asks the session's thread and waits for it: only for files that are there
    virtual QList<int> foreignFiles(const QString &id, const QList<int> &indexes) { Q_UNUSED(id) Q_UNUSED(indexes) return {}; }
    // [own2-612] what proves which files of torrent `id` libtorrent wrote, for a delete (Download::diskPlan): per file the
    // bytes it wrote or is writing (pieces it has, blocks being written or written; not blocks only asked of a peer),
    // and the identities noted when it had made a file (Record::origins, mx::FileIdentity::toVariant). Nothing read from
    // the disk. Asks the session's thread and waits for it. known false: not answered (nothing proven by it)
    struct FileOrigins {
        bool known = false;
        QList<qint64> written;
        QMap<int, QVariantMap> origins;
        QString savePath;   // [own2-612] leftWord: the folder it was in as it left (the plan's must be the same)
    };
    virtual FileOrigins fileOrigins(const QString &id) { Q_UNUSED(id) return {}; }
    // [own2-612] a delete: the backend takes what fileOrigins says of torrent `id` at the last moment it can, as removeTorrent
    // takes it out of the session (no peer sends it a block after that; the blocks being written are counted; only the
    // files it wants, of the others what it wrote is in its .parts file), with the origins noted until then. Asked right
    // before removeTorrent; leftWord gives it (once) when torrentRemoved came. known false: none (not asked, never in the
    // session, no metadata): the delete goes by what it knew at the click
    virtual void wantLeftWord(const QString &id) { Q_UNUSED(id) }
    virtual FileOrigins leftWord(const QString &id) { Q_UNUSED(id) return {}; }
    // [seed-611] THE question for what is kept per torrent (upload totals, audit-611): the torrent is in the session,
    // held out of it (one without its row whose files are not shared, one waiting for its folder), or still to come
    // at the start. false: nothing of it is left here
    virtual bool holdsTorrent(const QString &id) const { return torrents().contains(id); }
    // [seed-611] for the clean-up after an update (audit-611): the part files (.<info hash>.parts) of torrents that are
    // gone, in these folders. The caller knows they are gone (no row, no kept download, no delete waiting for them);
    // one of a torrent this backend holds or has a record of stays. Works in the background
    virtual void removeLeftPartFiles(const QStringList &folders, const QStringList &infoHashes) { Q_UNUSED(folders) Q_UNUSED(infoHashes) }
    virtual void pauseTorrent(const QString &id) = 0;
    virtual void resumeTorrent(const QString &id) = 0;
    // [iss-5] The seeding of a finished torrent, paused by the user (no uploads, no announces, its peers let
    // go) or let go on again. Kept by the backend over a restart (TorrentSnapshot::seedPaused); the seeding
    // limits and the shared-files rule never resume a torrent paused like this. false = unsupported or not
    // known (the caller then uses pauseTorrent / resumeTorrent).
    virtual bool setSeedingPaused(const QString &id, bool paused) { Q_UNUSED(id) Q_UNUSED(paused) return false; }
    // [bundle-1] indexes: exactly the files to fetch (every index for every file); {-1} wants none for now. Unlike
    // TransferService::setWantedFiles an empty list is not "every file": once the metadata is known it wants none, before
    // that it leaves the wish as it was. The engine sends explicit lists only (Download::setWantedFiles)
    virtual void setWantedFiles(const QString &id, const QList<int> &indexes) = 0;
    virtual void setTorrentPriority(const QString &id, int priority) = 0;
    // Check every piece on disk again. [ver-1] A paused torrent is checked too and stays paused
    // afterwards (nothing is fetched); TorrentSnapshot::checksDone grows by one when it has ended.
    virtual void recheck(const QString &id) = 0;
    // [after-files] the files of `files` (indexes) of a finished torrent that it does not want (priority 0) are to go
    // from the disk: the pieces they share with wanted files are read and kept in memory, libtorrent closes the files,
    // then the snapshot names them in dropReleased. The backend deletes nothing: the engine does, then dropFilesDone();
    // after it a check makes libtorrent forget what it had of them and the kept pieces are written again (their part of
    // a gone file into the torrent's part file), so the wanted files stay complete and seeded. A piece that cannot be
    // read: nothing is released. [frag-611] Also while it downloads: then only files libtorrent made (an origin) of a
    // public torrent with v1 hashes go, and instead of the check the torrent leaves the session and comes back at once
    // with resume data that no longer claims their pieces (bt_drop.cpp); the answer is a new dropSerial either way
    virtual void dropFiles(const QString &id, const QList<int> &files) { Q_UNUSED(id) Q_UNUSED(files) }
    // [after-files] the engine is done with the released files: `removed` some went (the check and the kept pieces
    // follow), false: none went (libtorrent goes on with them as they are)
    virtual void dropFilesDone(const QString &id, bool removed) { Q_UNUSED(id) Q_UNUSED(removed) }
    virtual void reannounce(const QString &id) = 0;
    virtual QStringList torrents() const = 0;
    virtual TorrentSnapshot snapshot(const QString &id) const = 0;   // cheap (cached, ≤1 s old)
    // Per-piece SHA-1 (v1) so the engine can pre-verify foreign data; empty if no metadata yet.
    virtual QByteArray pieceHash(const QString &id, int piece) const = 0;
    // Tell libtorrent not to pick these pieces itself for now (the engine fetches them elsewhere),
    // or give them back (reserve = false).
    virtual void reservePieces(const QString &id, const QList<int> &pieces, bool reserve) = 0;
    // Feed a complete piece obtained from another network. Verified asynchronously:
    // → torrentPieceFinished or torrentPieceFailed.
    virtual void injectPiece(const QString &id, int piece, const QByteArray &data) = 0;
    // Share an existing local file as a (single-file) torrent: hash it, seed it, announce to DHT.
    // Async → torrentAdded. Returns false if the file cannot be read.
    virtual bool seedLocalFile(const QString &path, QString *error) = 0;
    // Signals are declared on the QObject returned here (see TorrentEvents).
    virtual QObject *torrentEvents() = 0;
    // [engine-3] Move a torrent's files to another directory (libtorrent move_storage), async →
    // TorrentEvents::torrentStorageMoved. Fails (no overwrite) when a file of the same name exists
    // at the target. Returns false at once if unsupported or the torrent is unknown.
    virtual bool moveStorage(const QString &id, const QString &newSaveDir) { Q_UNUSED(id) Q_UNUSED(newSaveDir) return false; }
    // [net-611] the engine took up a cut move the snapshot told of (TorrentSnapshot::cutMoveTo) and leaves the torrent
    // where it is: the backend forgets the move
    virtual void cutMoveSettled(const QString &id) { Q_UNUSED(id) }
    // [diag-1] connection counters of one torrent (valid = false when unsupported / unknown)
    virtual TorrentDiag torrentDiagnostics(const QString &id) const { Q_UNUSED(id) return {}; }
    // [dl-1] download order of one torrent: sequential = libtorrent's sequential_download flag
    // (wanted files in file order); firstLast = the pieces of the head and tail band of every wanted
    // file (mx::order::headBandBytes / tailBandBytes) get the top piece priority. Not persisted by the
    // backend: the engine sets it again whenever it (re)attaches to the torrent. Returns false when
    // unsupported (the torrent then downloads in libtorrent's normal order).
    virtual bool setDownloadOrder(const QString &id, bool sequential, bool firstLast)
    { Q_UNUSED(id) Q_UNUSED(sequential) Q_UNUSED(firstLast) return false; }
    // [str-1] streaming: the pieces a player waits for, most urgent first, each with a deadline in
    // ms from now. restrict = nothing else of the torrent is fetched (every other piece gets
    // priority 0); else the other pieces keep their priority. mode 0 = piece deadlines (libtorrent's
    // time-critical picker) plus the top priority, mode 1 = the top priority only. An empty list
    // with restrict = false ends streaming for the torrent. false = unsupported.
    virtual bool setStreamPieces(const QString &id, const QList<QPair<int, int>> &pieceDeadlines, bool restrict, int mode)
    { Q_UNUSED(id) Q_UNUSED(pieceDeadlines) Q_UNUSED(restrict) Q_UNUSED(mode) return false; }
    // [str-1] torrents saved below this folder are stream caches: never preallocated, and they fetch
    // nothing until setStreamPieces names pieces (also when restored after a restart of the backend)
    virtual void setStreamCacheDir(const QString &dir) { Q_UNUSED(dir) }
    // [str-1] a verified piece is not at once in its file: the backend checks a piece in memory and
    // writes it a moment later. Asks to be told with TorrentEvents::torrentPieceOnDisk when the bytes
    // of these verified pieces can be read from the torrent's files (the files are compared with the
    // verified piece). A piece that is not verified yet is ignored; asking twice is harmless.
    // false = unsupported: a finished piece has to be taken as written.
    virtual bool confirmPiecesOnDisk(const QString &id, const QList<int> &pieces)
    { Q_UNUSED(id) Q_UNUSED(pieces) return false; }
    // [safe-1] The same for a whole torrent: everything the backend verified and still holds in
    // memory is written to the files; TorrentEvents::torrentFlushed follows (also for a torrent that
    // is gone meanwhile). false = unsupported, or the torrent is not known: nothing to wait for.
    virtual bool flushTorrent(const QString &id) { Q_UNUSED(id) return false; }
    // [trk-1] The tracker list of a torrent. requestTrackers: the answer is TorrentEvents::torrentTrackers
    // (false = the torrent is not known). editTrackers: kept with the torrent, OctoMX's own additions
    // do not undo it; for a torrent that is not there yet it holds from the moment it is added.
    // trackersIn: what a magnet link or a .torrent file on the disk would be added with.
    virtual bool requestTrackers(const QString &id) { Q_UNUSED(id) return false; }
    virtual bool editTrackers(const QString &id, const TrackerEdit &edit) { Q_UNUSED(id) Q_UNUSED(edit) return false; }
    virtual TorrentTrackers trackersIn(const QString &uri) const { Q_UNUSED(uri) return {}; }
    // [iss-12] Rename files of a torrent on the disk: `paths` = file index -> new path relative to the save
    // folder, as TorrentFile::path (with the top folder of a torrent of several files). Only the names on
    // the disk change: the info-hash, the metadata peers get and the pieces stay, nothing is checked again,
    // the torrent goes on downloading or seeding. Async -> TorrentEvents::torrentRenamed. All or nothing: a
    // file that cannot be renamed (in use, read-only disk, a file of that name there) undoes the ones
    // renamed before it. Kept by the backend over a restart, a crash in the middle included (each file is
    // found under its old or its new name). Folders left empty by a rename are removed. For a torrent
    // that is not there yet the names hold from the moment it is added (no event). false = refused at
    // once (unknown file index, a rename runs, no metadata), *error says why.
    virtual bool renameTorrentFiles(const QString &id, const QMap<int, QString> &paths, QString *error)
    {
        Q_UNUSED(id) Q_UNUSED(paths)
        if (error) *error = QStringLiteral("not supported");
        return false;
    }
    // [iss-12] A shared file seeded as a torrent (seedLocalFile) was renamed on the disk (from -> to, the
    // same folder): the torrent seeds it under the new name with the same info-hash (the name inside the
    // torrent stays). false = no such seed.
    virtual bool followRenamedFile(const QString &from, const QString &to) { Q_UNUSED(from) Q_UNUSED(to) return false; }
    // [iss-12] The names of a torrent's files are decided once, before it can write a byte (a .torrent before the
    // add, a magnet link at its metadata: it downloads nothing until then), from what OctoMX knows, without reading
    // a file: a file another torrent of either session (open, I2P) has or will write gets a free name ("name
    // (2).ext"), unless that file is complete and of the same size (then both use it); so does a file of another
    // row of the transfer list or of the shared library of another size. Anything else is as in 5.15: a file on
    // the disk under the torrent's name is taken as its data and checked. torrentRenamed tells the free names.
    // knownFiles answers for the rows and the library: for each absolute path the size of the file that is or will
    // be there (-2: of a size not known yet, -1: none); torrentId is the torrent being named (its own row does not
    // count). Called on the main thread while a torrent is added or gets its metadata.
    using KnownFiles = std::function<QList<qint64>(const QString &torrentId, const QStringList &absPaths)>;
    virtual void setKnownFiles(KnownFiles knownFiles) { Q_UNUSED(knownFiles) }
    // [ask-612] A new torrent whose names are not decided yet can be held by the engine until the user has answered what
    // happens with the files of the same name that are in its folder (Download::lookExisting). namesGate is asked on the
    // main thread when the names would be decided (the add of a .torrent, the metadata of a magnet link, both again
    // after a restart while it is not decided): true holds the decision. While it is held nothing of the torrent can be
    // written (every file at priority 0, Record::namesDecided false, also over a restart). namesWait: it is held now.
    // decideNames: the engine's names (index -> path relative to the save folder, '/'; empty: the torrent's own), the
    // free names of other rows' and torrents' files on top as before; given before the session asks, they are used when
    // it does. false: the torrent is not held (its names were decided before). hasNamesGate: the backend holds names when
    // asked (a backend without it decides them as before, and the engine never waits for it).
    // The gate answers 1 (held), 0 (no download holds it) or -1 (the engine does not know yet: not started, its rows not
    // read, or going). fromUrl: the http(s) address a .torrent was fetched from, while it is added (the download that
    // asked for that address holds it before it knows the torrent's id); empty otherwise. A torrent whose names wait
    // while the gate answers 0 for a while is decided by the backend itself: a file of its names that is on the disk gets
    // a free name beside it, never written into (nobody can be asked)
    using NamesGate = std::function<int(const QString &torrentId, const QString &fromUrl)>;
    virtual void setNamesGate(NamesGate gate) { Q_UNUSED(gate) }
    virtual bool hasNamesGate() const { return false; }
    virtual bool namesWait(const QString &id) const { Q_UNUSED(id) return false; }
    virtual bool decideNames(const QString &id, const QMap<int, QString> &names) { Q_UNUSED(id) Q_UNUSED(names) return false; }
#define MX_BT_NAMES_GATE 2   // [ask-612] the calls above exist (2: the gate answers 1/0/-1 and is given the address)
};
// The QObject returned by TorrentBackend::torrentEvents() has these signals:
class TorrentEvents : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
signals:
    void torrentAdded(const QString &id);
    void torrentMetadata(const QString &id);                 // name / files / piece hashes now known
    void torrentChanged(const QString &id);                  // ≤ 1/s per torrent
    void torrentPieceFinished(const QString &id, int piece); // verified (from peers or injected)
    void torrentPieceFailed(const QString &id, int piece);   // hash failure
    // [str-1] the bytes of a verified piece are in the torrent's files (confirmPiecesOnDisk)
    void torrentPieceOnDisk(const QString &id, int piece);
    // [safe-1] answer to flushTorrent(): what was verified is in the files
    void torrentFlushed(const QString &id);
    void torrentFinished(const QString &id);
    void torrentTrackers(const QString &id, const mx::TorrentTrackers &trackers);   // [trk-1]
    void torrentRemoved(const QString &id);
    void torrentError(const QString &id, const QString &text);
    // [engine-3] answer to moveStorage(): ok → files now under savePath; else error (old place kept)
    void torrentStorageMoved(const QString &id, const QString &savePath, bool ok, const QString &error);
    // [iss-12] answer to renameTorrentFiles(): ok -> the files have their new names; else error (the old names kept)
    void torrentRenamed(const QString &id, bool ok, const QString &error);
};

// ---------------------------------------------------------------- chat backend (CanChat)
// Implemented by the overlay plugin; the core ChatService forwards to it and adds persistence.
// [core] Conventions: the backend must NOT echo the local user's own room/private messages back
// through messageReceived (the core ChatService shows them itself); slash commands are parsed by
// the core, sendRoomMessage() receives plain text with kind Message or Action (/me).
class ChatBackend {
public:
    virtual ~ChatBackend() = default;
    virtual void refreshRoomList() = 0;
    virtual QList<ChatRoomInfo> roomList() const = 0;
    virtual void joinRoom(const QString &roomIdOrName) = 0;
    virtual void leaveRoom(const QString &roomId) = 0;
    virtual QList<ChatUser> roomUsers(const QString &roomId) const = 0;
    virtual void sendRoomMessage(const QString &roomId, const QString &text, ChatKind kind) = 0;
    virtual void sendPrivateMessage(const UserRef &to, const QString &text) = 0;
    virtual void setTopic(const QString &roomId, const QString &topic) = 0;
    // [added by core-5] the room's message of the day (lines separated by '\n'); a joining member
    // gets the topic as a ChatKind::Topic line and the MOTD as ChatKind::Motd lines
    virtual void setMotd(const QString &roomId, const QString &motd) { Q_UNUSED(roomId) Q_UNUSED(motd) }
    virtual QObject *chatEvents() = 0;                       // a ChatEvents
    // [added by ovl-2] a private message with the core's message id. A backend that returns true reports
    // its delivery through ChatEvents::privateMessageStatus(to, msgId, ...); false: no delivery reports
    virtual bool sendPrivateMessageWithId(const UserRef &to, const QString &text, const QString &msgId)
    {
        Q_UNUSED(msgId)
        sendPrivateMessage(to, text);
        return false;
    }
    // [added by ovl-2] the core did not show an incoming private message (privacy rules the backend
    // cannot check itself). Called synchronously from the messageReceived handler; the backend may tell
    // the sender ("not accepting private messages"). reason: "hotlist" | "nobody" | "restricted"
    virtual void refusePrivateMessage(const ChatMessage &msg, const QString &reason) { Q_UNUSED(msg) Q_UNUSED(reason) }
};
class ChatEvents : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
signals:
    void roomListChanged();
    void roomJoined(const mx::ChatRoomInfo &room);
    void roomLeft(const QString &roomId);
    void roomUpdated(const mx::ChatRoomInfo &room);
    void roomUsersChanged(const QString &roomId);
    void messageReceived(const mx::ChatMessage &msg);
    void userPresence(const mx::UserRef &u, bool online, int files, const QString &connection);
    // [added by ovl-2] delivery of a PM sent with sendPrivateMessageWithId (status: a PmDelivery)
    void privateMessageStatus(const mx::UserRef &to, const QString &msgId, int status, const QString &detail);
};

} // namespace mx

Q_DECLARE_METATYPE(mx::PortProbe)   // [diag-1]
Q_DECLARE_METATYPE(mx::PortMapping)

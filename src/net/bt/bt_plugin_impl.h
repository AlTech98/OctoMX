// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: BitTorrent plugin facade (main thread). Private to mxnet_bt.
#pragma once

#include <functional>

#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QThread>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>

#include <atomic>
#include <memory>

#include "bt_plugin.h"
#include "bt_worker.h"
#include "mx/dht_counts.h"
#include "mx/file_identity.h"   // [seed-611]
#include "mx/torrent_announce.h"
#include "mx/torrent_walk.h"
#include "mx/hash_gate.h"
#include "mx/i2p.h"
#include "mx/offline_files.h"
#include "mx/torrent_trace.h"
#include "mx/settings_keys.h"

class QNetworkAccessManager;
class QNetworkReply;   // [parent-files]

namespace mx {
namespace bt {

class BtPlugin : public NetworkPlugin, public TorrentBackend, public BitTorrentControl, public WorkerSink,
                 public OfflineFilesSink,    // [iss-47] B6
                 public DhtCountsSource,     // [iss-47] round 3
                 public TorrentAnnouncer,    // [iss-51]
                 public TorrentWalker {      // [load-604]
    Q_OBJECT
public:
    explicit BtPlugin(QObject *parent = nullptr);
    ~BtPlugin() override;
    // [i2p-1] how long a torrent moved to or from "only over I2P" waits before the other session starts it
    void setI2pSwitchDelay(int minMs, int maxMs)
    {
        m_switchMinMs = minMs;
        m_switchMaxMs = qMax(minMs, maxMs);
        if (m_hidden) m_hidden->setI2pSwitchDelay(minMs, maxMs);
    }
    // [i2p-3] how long a session may take to end when the plugin is destroyed (Worker::teardown())
    void setSessionEndLimit(int ms)
    {
        m_sessionEndMs = ms;
        if (m_hidden) m_hidden->setSessionEndLimit(ms);
    }

    // NetworkPlugin
    Net net() const override { return Net::BitTorrent; }
    int capabilities() const override { return CanServe; }
    void init(const PluginContext &ctx) override;
    void start() override;
    void stop() override;
    void prepareStop(bool closeNow) override;   // [safe-1]
    bool savePending() const override;
    NetworkStatus status() const override { return m_status; }
    QList<ServerEntry> servers() const override;
    void addServer(const QString &address, const QString &name) override;
    void removeServer(const QString &id) override;
    void connectServer(const QString &id) override;
    void setSharedFiles(const QList<SharedFile> &files) override;
    PublishInfo publishInfo(const SharedFile &f) const override;   // [pubview]
    void setOfflineFiles(const QStringList &paths) override;   // [iss-47] B6
    // [iss-47] audit point 4: what proves that the torrent is announced and reached (saved with it); empty if unknown
    TorrentTrace torrentTrace(const QString &id) const { return m_traces.value(id); }
    void setOwnIndexAgeForTests(qint64 ms) { m_ownMaxAgeMs = ms; }
    // [seed-611] bt_norow.cpp
    bool keepWithoutRow(const QString &id) override;
    bool takeRowBack(const QString &id) override;
    QList<int> foreignFiles(const QString &id, const QList<int> &indexes) override;   // [seed-611]
    FileOrigins fileOrigins(const QString &id) override;   // [own2-612]
    void wantLeftWord(const QString &id) override;   // [own2-612]
    FileOrigins leftWord(const QString &id) override;
    bool holdsTorrent(const QString &id) const override;
    void removeLeftPartFiles(const QStringList &folders, const QStringList &infoHashes) override;
    DhtCounts dhtCounts() const override { return m_dhtCounts; }   // [iss-47] round 3
    // [maps-1] bt_map.cpp
    bool hasMap() const override { return true; }
    void setMapWatched(bool on) override;
    NetworkMap networkMap() const override { return m_map; }
    QList<MapCounter> mapCounters() const override { return m_mapCounters; }
    void askMapForTests();   // now, instead of at the next second
    // [load-604] the snapshots of both sessions in place (the same torrents as torrents())
    void forEachTorrent(const std::function<void(const TorrentSnapshot &)> &fn) const override
    {
        for (const TorrentSnapshot &s : std::as_const(m_snap)) fn(s);
        if (m_hidden)
            for (const TorrentSnapshot &s : std::as_const(m_hidden->m_snap)) fn(s);
    }
    bool announceNow(const QString &id, std::function<void(const AnnounceResult &)> done) override;   // [iss-51]
    void cancelUpload(const QString &uploadId) override;
    // [diag-1]
    PluginDiagnostics diagnostics() const override { return m_sessionDiag; }
    QList<MemoryUse> memoryUse() const override;   // [iss-11]
    void recheckConnectivity() override;
    void portMappingChanged(const PortMapping &m) override;
    // [parent-files] bt_probe.cpp: the file list of a torrent for "Files Of This Torrent..."
    void requestBundleFiles(const FileHashes &h) override;   // only what is here (cheap, never the swarm)
    void requestTorrentFiles(const TorrentFilesAsk &ask) override;
    void cancelTorrentFiles(quint32 token) override;
    static constexpr int kMaxProbes = 3;           // metadata-only fetches at once (per session); more wait their turn
    static constexpr int kProbeMs = 120000;        // one probe's limit (DHT lookup, trackers, peers, the metadata)
    static constexpr int kMetaKeep = 16;           // fetched metadata kept for the download that may follow ...
    static constexpr qint64 kMetaKeepMs = 3600000; // ... for an hour
    void setProbeLimitMs(int ms) { m_probeMs = ms; if (m_hidden) m_hidden->m_probeMs = ms; }   // tests
    int probesRunning() const { return m_probeRunning; }   // tests: started, not yet ended
    int probesWaiting() const { return int(m_probeQueue.size()); }
    int probesInSession() const { return m_worker ? m_worker->probesInSession() : 0; }
    bool hasProbeMetadata(const QString &id) const { return m_meta.contains(id); }
    // [probe-604] tests: a fetch of the swarm also for a torrent of ours (the worker must then keep the two apart)
    void setProbeOwnTorrentsForTests(bool on) { m_probeOwnForTests = on; }
    TorrentDiag torrentDiagnostics(const QString &id) const override { return (hiddenSide(id) ? m_hidden : this)->m_torrentDiag.value(id); }

    // TorrentBackend
    QString addTorrent(const QString &uri, const QByteArray &torrentFile, const QString &saveDir, bool paused,
                       const QList<int> &wantedFiles, QString *error) override;
    void removeTorrent(const QString &id, bool deleteFiles) override;
    void pauseTorrent(const QString &id) override;
    void resumeTorrent(const QString &id) override;
    bool setSeedingPaused(const QString &id, bool paused) override;   // [iss-5]
    void setWantedFiles(const QString &id, const QList<int> &indexes) override;
    void setTorrentPriority(const QString &id, int priority) override;
    void recheck(const QString &id) override;
    void dropFiles(const QString &id, const QList<int> &files) override;   // [after-files]
    void dropFilesDone(const QString &id, bool removed) override;         // [after-files]
    bool moveStorage(const QString &id, const QString &newSaveDir) override;   // [engine-3]
    void cutMoveSettled(const QString &id) override;                           // [net-611]
    void reannounce(const QString &id) override;
    QStringList torrents() const override;
    TorrentSnapshot snapshot(const QString &id) const override { return (hiddenSide(id) ? m_hidden : this)->m_snap.value(id); }
    // [i2p-1] bt_i2p.cpp
    QString addTorrentI2p(const QString &uri, const QByteArray &torrentFile, const QString &saveDir, bool paused,
                          const QList<int> &wantedFiles, I2pMode mode, QString *error) override;
    I2pMode torrentI2pMode(const QString &id) const override;
    bool setTorrentI2pMode(const QString &id, I2pMode mode) override;
    BtPlugin *hiddenPlugin() const { return m_hidden; }   // tests
    QThread *sessionThread() const { return m_thread; }   // tests ([i2p-2] a test holds the worker up there)
    QByteArray pieceHash(const QString &id, int piece) const override;
    void reservePieces(const QString &id, const QList<int> &pieces, bool reserve) override;
    bool setDownloadOrder(const QString &id, bool sequential, bool firstLast) override;   // [dl-1]
    bool setStreamPieces(const QString &id, const QList<QPair<int, int>> &pieceDeadlines, bool restrict, int mode) override;   // [str-1]
    void setStreamCacheDir(const QString &dir) override;   // [str-1]
    bool confirmPiecesOnDisk(const QString &id, const QList<int> &pieces) override;   // [str-1]
    bool flushTorrent(const QString &id) override;   // [safe-1]
    bool requestTrackers(const QString &id) override;   // [trk-1]
    bool editTrackers(const QString &id, const TrackerEdit &edit) override;
    TorrentTrackers trackersIn(const QString &uri) const override;
    bool renameTorrentFiles(const QString &id, const QMap<int, QString> &paths, QString *error) override;   // [iss-12] bt_rename.cpp
    bool followRenamedFile(const QString &from, const QString &to) override;
    void setKnownFiles(KnownFiles knownFiles) override;   // [iss-12] bt_rename.cpp
    void setNamesGate(NamesGate gate) override;           // [ask-612] bt_rename.cpp
    bool hasNamesGate() const override { return true; }   // [ask-612]
    bool namesWait(const QString &id) const override;
    QString torrentIdOfFile(const QString &path, QString *v1 = nullptr) const override;   // [mine-612]
    bool decideNames(const QString &id, const QMap<int, QString> &names) override;
    void injectPiece(const QString &id, int piece, const QByteArray &data) override;
    bool seedLocalFile(const QString &path, QString *error) override { return startSeed(path, error, false); }
    QObject *torrentEvents() override { return m_events; }

    // BitTorrentControl
    void setRateLimits(int downBps, int upBps) override;
    int downloadRateLimit() const override { return m_appliedDown; }
    int uploadRateLimit() const override { return m_appliedUp; }
    void addPeer(const QString &id, const QString &endpoint) override;

    // WorkerSink (called on the main thread)
    void wTorrentAdded(const TorrentSnapshot &snap, const QString &seededPath) override;
    void wTorrentMetadata(const QString &id, const QByteArray &pieceHashes, const TorrentSnapshot &snap,
                          const std::shared_ptr<const lt::torrent_info> &ti, bool decide = false, bool engine = false) override;
    void wNamesDecided(const QString &id, const TorrentSnapshot &snap, const QString &text) override;   // [iss-12]
    void wLibraryBatch(const QList<RestoredSeed> &seeds, const QList<QPair<QString, QString>> &notRestored) override;   // [iss-9]
    void wRenamed(const QString &id, bool ok, const QString &error, const TorrentSnapshot &snap) override;   // [iss-12]

    // [iss-9] what the plugin did, for the tests (they count work instead of timing it)
    struct Counts {
        int addedInInit = 0;         // torrents handed to libtorrent while init() ran
        int libraryArrived = 0;      // library seeds of the last session that libtorrent got after init()
        int seedHashes = 0;          // files read to make a torrent of them
        qint64 seedIndexSteps = 0;   // entries of the seeded-file index looked at (SeedIndex)
        qint64 pieceFlushSteps = 0;  // torrents the worker looked at for piece events to pass on
        qint64 rowlessWrites = 0;    // [seed-611] synced writes of the notes of the rowless torrents
    };
    Counts counts() const
    {
        Counts c = m_counts;
        c.addedInInit = m_worker ? m_worker->addedInInit() : 0;
        c.seedIndexSteps = m_seeds.steps();
        c.pieceFlushSteps = m_worker ? m_worker->pieceFlushSteps() : 0;
        c.rowlessWrites = m_worker ? m_worker->rowlessWrites() : 0;
        return c;
    }
    // [seed-611] tests: `fn` runs on this thread once the session's thread has done what it was given before
    void afterSessionThread(std::function<void()> fn);
#define MX_BT_NOTES_BATCHED 1   // [seed-611] the notes of the rowless torrents: one file, written for a batch

    void wSnapshots(const QList<TorrentSnapshot> &snaps) override;
    void wPieces(const QString &id, const QList<int> &finished, const QList<int> &failed) override;
    void wPiecesOnDisk(const QString &id, const QList<int> &pieces) override;
    void wFlushed(const QString &id) override;
    void wTorrentFinished(const TorrentSnapshot &snap) override;
    void wTorrentRemoved(const QString &id) override;
    void wNoRowSettled(const QString &id, quint64 seq) override;   // [mine-614e]
    void keepNoRowWord(TorrentSnapshot &s) const;   // [mine-614e]
    void wLeftWord(const QString &id, const FileOrigins &word) override { m_leftWords.insert(id, word); }   // [own2-612]
    void wTorrentError(const QString &id, const QString &text) override;
    void wStorageMoved(const QString &id, const QString &path, bool ok, const QString &error) override;
    void wTrackers(const QString &id, const TorrentTrackers &trackers) override;   // [trk-1]
    void wStatus(const NetworkStatus &st, int dhtNodes) override;
    void wUploads(const QList<TransferInfo> &changed, const QStringList &finished) override;
    void wLog(const QString &text) override;
    void wTraces(const QHash<QString, TorrentTrace> &traces) override;   // [iss-47]
    void wDhtCounts(const DhtCounts &c) override { m_dhtCounts = c; }   // [iss-47] round 3
    void wMap(const NetworkMap &m) override;   // [maps-1]
    void wMapCounters(const QList<MapCounter> &c) override { m_mapCounters = c; }
    void wAnnounced(const QString &id, const AnnounceResult &r) override;   // [iss-51]
    void wAccount(qint64 wireDown, qint64 wireUp, qint64 payloadDown, qint64 payloadUp) override;
    void wWaiting(qint64 down, qint64 up) override;   // [bw-2]
    void wFlows(int upPeers) override;                // [limit-616]
    int m_upFlows = 0;                                // [limit-616] its peers that take data (last report)
    void wAccountDiscovery(qint64 down, qint64 up) override;   // [bw-2]
    void wDiag(const QHash<QString, TorrentDiag> &torrents, const PluginDiagnostics &session) override;
    void wProbeDone(const QString &id, const std::shared_ptr<const lt::torrent_info> &ti, const QString &failure) override;   // [parent-files]
    void wProbeGone(const QString &id) override;
    void wRowlessEnded(const QString &id, const QString &path) override { m_rowlessEnded.insert(id, path); }   // [seed-611]

private:
    template <typename F> void toWorker(F &&fn)
    {
        if (m_worker)
            QMetaObject::invokeMethod(m_worker, std::forward<F>(fn), Qt::QueuedConnection);
    }
    template <typename F> void toWorkerBlocking(F &&fn);
    QString addParams(std::shared_ptr<lt::add_torrent_params> atp, Record rec, const QByteArray &torrentBytes,
                      const QList<int> &wanted, QString *error);
    void fetchUrl(const QString &url, const QString &saveDir, bool paused, const QList<int> &wanted);
    // [parent-files] bt_probe.cpp
    struct ProbeWant {
        QSet<quint32> tokens;
        QHash<quint32, QByteArray> askIds;   // token -> the id its ask named (answers carry it)
        std::shared_ptr<lt::add_torrent_params> atp;
        QTimer *timer = nullptr;
        bool running = false;
    };
    QHash<QString, ProbeWant> m_probeWants;   // torrent id -> who waits for it
    QStringList m_probeQueue;
    int m_probeRunning = 0;
    int m_probeMs = kProbeMs;
    bool m_probeOwnForTests = false;   // [probe-604]
    struct Meta { std::shared_ptr<const lt::torrent_info> ti; qint64 atMs = 0; };
    QHash<QString, Meta> m_meta;   // id -> metadata fetched (a probe, a .torrent address)
    QHash<QString, QHash<quint32, QByteArray>> m_waitMeta;   // a torrent of ours that fetches its metadata: tokens wait for it
    QHash<quint32, QNetworkReply *> m_urlReplies;
    std::shared_ptr<const lt::torrent_info> cachedMeta(const QString &id);
    void keepMeta(const std::shared_ptr<const lt::torrent_info> &ti, const QString &alsoId);
    void answerFiles(quint32 token, const QByteArray &askId, const QString &name, const QList<BundleFile> &files);
    void answerFailure(quint32 token, const QByteArray &askId, const QString &why);
    void fetchTorrentUrl(const TorrentFilesAsk &ask, int which);
    void startProbe(quint32 token, const QByteArray &askId, const TorrentFilesAsk &ask);
    void launchProbes();
    void endProbe(const QString &id, const std::shared_ptr<const lt::torrent_info> &ti, const QString &failure);
    void failAllProbes(const QString &why);
    bool newTorrentsI2pOnly() const;
    void onSeedHashed(const QString &path, const QByteArray &torrent, const QString &error);
    QString defaultSaveDir() const;
    void loadNodes();
    void saveNodes();
    void reloadConfig();
    void applyCtxToConfig();   // [diag-1] client name / version, central port mapping, announce port
    void pollRates();
    void noteChanged(const QString &id);
    void flushChanged();

    // [i2p-1] the torrents that are only there over I2P: a plugin of its own with a session of its own.
    // Every call for a torrent goes to the side that has it (hiddenSide() is null for the normal one)
    BtPlugin *hiddenSide(const QString &id) const;
    void makeHiddenSide();
    void applyI2pConfig();
    void noteAlso(const QString &id, bool also);
    void showI2pWait(TorrentSnapshot &s) const;
    int splitBudget(int budget, int dir) const;
    BtPlugin *m_hidden = nullptr;
    bool m_isHidden = false;
    bool m_addAlso = false, m_addHeld = false;   // for the torrent being added now
    int m_switchMinMs = 10 * 60000, m_switchMaxMs = 30 * 60000;   // [i2p-1] a torrent moved to or from "only" starts this much later
    int m_sessionEndMs = Worker::kSessionEndMs;   // [i2p-3]
    QSet<QString> m_also, m_moving;
    // [i2p-616] the open side: torrents that left the hidden session in this run (removed, or moved here): their hidden
    // record may still be on the disk a moment (its worker deletes it), they are no unread record
    QSet<QString> m_hiddenLeft;
    bool hiddenRecordUnread(const QString &id) const;

    PluginContext m_ctx;
    QString m_dataDir;
    Config m_cfg;
    QString m_streamDir;   // [str-1] stream caches: sparse, not persisted
    bool m_inited = false;
    bool m_started = false;
    bool m_quitPrepared = false, m_quitHurry = false;   // [safe-1]
    QThread *m_thread = nullptr;
    Worker *m_worker = nullptr;
    BitTorrentEvents *m_events = nullptr;
    NetworkStatus m_status;
    QHash<QString, TorrentSnapshot> m_snap;
    // [mine-614e] the plugin's word on a torrent's row (keepWithoutRow, takeRowBack) until the worker has settled it: a
    // report the worker made before it took the word, and that comes after it, does not undo it
    struct NoRowWord { quint64 seq = 0; bool noRow = false; };
    QHash<QString, NoRowWord> m_noRowWord;
    quint64 m_noRowSeq = 0;
    QStringList m_order;
    QHash<QString, QByteArray> m_pieceHashes;
    QHash<QString, std::shared_ptr<const lt::torrent_info>> m_seedTi;   // [iss-9] library seeds: no copy of their hashes
    QHash<QString, TrackerEdit> m_trackerEdits;   // [trk-1] for torrents that are not added yet
    // [flaky-1] the last edit sent to the worker, per torrent: a move to the other session ([i2p-1]) takes it along. The
    // worker writes it into the record only when it gets to it (seconds later behind synced writes, or once the torrent
    // is in libtorrent), and the move read the record before that: the edit was lost
    QHash<QString, TrackerEdit> m_editsSent;
    QSet<QString> m_resumedHere;   // [flaky-1] resumed in the normal session, the worker has not said "ran openly" yet
    void keepRanOpenly(TorrentSnapshot &s);
    // [i2p-2] paused by the user here (pauseTorrent, setSeedingPaused): paused, whatever a report of the worker taken
    // before it got to the pause says, until the user resumes it. A move to the other session ([i2p-1]) starts it as the
    // snapshot says: an older report set "paused" back, and the torrent ran and announced there
    QSet<QString> m_pausedHere;
    void keepPaused(TorrentSnapshot &s) const;
    // [i2p-2] the last priority and the last wanted files sent to the worker: a move takes them along (the record holds
    // the priority only once the worker got to it, the snapshot the wanted files only once the worker reported them)
    QHash<QString, int> m_prioritySent;
    QHash<QString, QList<int>> m_wantedSent;
    QHash<QString, QMap<int, QString>> m_nameEdits;   // [iss-12] file names for torrents that are not added yet
    // [iss-12] bt_rename.cpp: the names of a torrent's files, decided before it can write (TorrentBackend::setKnownFiles).
    // files: index -> (path relative to the save folder, '/'; size), pads left out. Returns index -> free name for
    // the files that get one; *told: "a" -> "a (2)" for each
    QMap<int, QString> freeNames(const QString &id, const QString &save, const QMap<int, QPair<QString, qint64>> &files,
                                 QStringList *told) const;
    BtPlugin *openSide() const;   // the plugin of the open session (this one, or the parent of the hidden side)
    void overlayNames(TorrentSnapshot &s) const;   // the decided names until the worker has them (m_namesOverlay)
    KnownFiles m_knownFiles;   // on the open side
    // [ask-612] the engine holds the decision of a torrent's names (TorrentBackend::setNamesGate): on the open side; per
    // side the torrents it holds (true: the session asked for the names already, false: not yet) and the names the
    // engine gave before the session asked
    NamesGate m_namesGate;
    QHash<QString, bool> m_namesGated;
    QHash<QString, QMap<int, QString>> m_namesGiven;
    // the gate's answer (1 held, 0 no download holds it, -1 the engine does not know yet, or there is no gate); fromUrl: the
    // address a fetched .torrent came from, while it is added
    int gateAnswer(const QString &id, const QString &fromUrl = QString()) const;
    void decideGiven(const QString &id, const QMap<int, QString> &given);   // the session asked: the names now
    // a torrent whose names wait while no download holds them (the gate answers 0 for kOrphanMs): decided here, after a
    // look at its folder off the main thread (a file of its names there gets a free name beside it)
    QTimer m_orphanTimer;
    QHash<QString, qint64> m_orphanSince;   // id -> since when (m_clock) the gate answers 0
    QSet<QString> m_orphanLooking;
    void gateNoted();                       // a torrent was held: the timer runs
    void checkOrphans();
    QString m_addingFromUrl;                // [ask-612] fetchUrl(): the address of the .torrent being added
    QHash<QString, QMap<int, QString>> m_namesOverlay;   // decided at the metadata, not in the worker's snapshots yet
    QSet<QString> m_renaming;                         // [iss-12] a rename runs
    // the library files seeded as torrents: canonical path → id, and [iss-9] the other way (one lookup per id).
    // Every entry looked at is counted, so a test sees when something goes through all of them per file again
    class SeedIndex
    {
    public:
        bool hasPath(const QString &path) const { ++m_steps; return m_byPath.contains(path); }
        QString idOf(const QString &path) const { ++m_steps; return m_byPath.value(path); }
        bool hasId(const QString &id) const { ++m_steps; return m_byId.contains(id); }
        void note(const QString &path, const QString &id);
        void forgetId(const QString &id);
        template <typename F> void forEach(F &&f) const
        {
            for (auto it = m_byPath.cbegin(); it != m_byPath.cend(); ++it) {
                ++m_steps;
                f(it.key(), it.value());
            }
        }
        qint64 steps() const { return m_steps; }
    private:
        QHash<QString, QString> m_byPath;
        QMultiHash<QString, QString> m_byId;
        mutable qint64 m_steps = 0;
    };
    SeedIndex m_seeds;
    void forgetQuietly(const QString &id);   // [iss-9]
    QSet<QString> m_hashing;                      // canonical paths being hashed
    QList<SharedFile> m_lastShared;               // [net-3] the Library's last list
    QStringList m_lastOffline;                    // [net-611] the last setOfflineFiles (for the I2P session)
    QHash<QString, QString> m_canon;    // [hash-1] shared path -> canonicalPath()
    QSet<QString> m_seedWanted;                   // [net-3] canonical paths that may be seeded (bt/seedLibrary)
    QSet<QString> m_offline;                      // [iss-47] B6 canonical paths of shared files whose folder is offline
    QHash<QString, TorrentTrace> m_traces;        // [iss-47] the worker's, as it last told them
    QHash<QString, FileOrigins> m_leftWords;      // [own2-612] TorrentBackend::leftWord, until the engine takes it
    DhtCounts m_dhtCounts;                        // [iss-47] round 3
    NetworkMap m_map;                             // [maps-1] the worker's last one
    QList<MapCounter> m_mapCounters;
    QHash<QString, QList<std::function<void(const AnnounceResult &)>>> m_announceAsked;   // [iss-51] id -> who waits
    bool m_haveShared = false;
    QHash<QString, QString> m_libraryDupes;       // [net-3] shared file -> the download torrent that is the same
    // [pubview] the files of the user's own torrents (not library seeds): full path -> torrent id, made again from
    // the snapshots when asked and older than m_ownMaxAgeMs (publishInfo is asked for many files in a row)
    PublishInfo torrentInfo(const BtPlugin *side, const QString &id, PublishReason kind) const;
    mutable QHash<QString, QString> m_ownFiles;
    // [mine-614] files of those torrents that are not wanted (priority 0) and complete: every piece that touches them
    // is had, and libtorrent serves pieces it has whatever the priority (a torrent added again with only a new file
    // ticked). Full path -> torrent id, and their sizes; only for what the column says (publishInfo), not for
    // coveringTorrent
    mutable QHash<QString, QString> m_heldFiles;
    mutable QHash<QString, qint64> m_heldSizes;
    mutable QElapsedTimer m_ownBuilt;
    qint64 m_ownMaxAgeMs = 2000;
    // [seed-611] bt_norow.cpp. A shared file that is a file of a torrent in the session (with its row or without it) is
    // offered with that torrent, never with one of OctoMX (bt/seedLibrary); nor one of a private torrent that left the
    // session with its files kept, while it is unchanged (private-files.json)
    void buildOwnFiles() const;                    // m_ownFiles when older than m_ownMaxAgeMs
    bool sharedOnBitTorrent(const QString &path) const;   // in the library's last list (net-611: and on for BitTorrent)
    QSet<QString> m_sharedCanon;                   // the canonical paths of that list
    // [net-611] G4 the folders switched off per network, as the library spells them and canonical (setSharedFiles)
    FolderNets m_nets;
    bool offByFolder(const QString &path) const { return !path.isEmpty() && (m_nets.offAt(path) & FolderNets::bit(Net::BitTorrent)); }
    // [mine-614b] a BEP 47 pad file (priority 0 and counted as had: never a file it serves or that is listed)
    static bool padFile(const TorrentFile &tf)
    {
        const QString p = QDir::fromNativeSeparators(tf.path);
        return p.startsWith(QLatin1String(".pad/")) || p.contains(QLatin1String("/.pad/"));
    }
    void ownFilesChanged() { m_ownBuilt.invalidate(); }
    mutable QHash<QString, qint64> m_ownSizes;     // full path -> the size of that file in its torrent
    QString coveringTorrent(const QString &canonPath, qint64 size, const QString &asListed = QString()) const;   // id, or empty
    // a file of a private torrent that left the session: at its noted path, or under another name (renamed, moved or
    // linked: the same mx::FileIdentity), or a copy (the same size and time; a hint that is enough to say no)
    bool privateOrigin(const QString &canonPath, qint64 size = -1) const;
    bool offeredByOrigin(const QString &canonPath, qint64 size, const QString &asListed = QString()) const
    {
        return !coveringTorrent(canonPath, size, asListed).isEmpty() || privateOrigin(canonPath, size);
    }
    bool notePrivateOrigin(const TorrentSnapshot &sn);   // it leaves the session, its files stay (true: a file noted)
    void loadPrivateOrigins();
    bool savePrivateOrigins() const;
    // the file is written once for every change of one pass of the event loop (150 private rows removed at once: one
    // synced write, not 150 on the window's thread); the removals that wait for their notes are posted after it
    void privateOriginsChanged();
    void flushPrivateOrigins();
    bool m_privateDirty = false, m_privateFlushQueued = false;
    QList<std::function<void()>> m_afterPrivateSave;
    // setSharedFiles: an entry whose file was deleted goes (mx::fileFate), unless a shared file is it under another
    // name (the entry follows it); else it stays: it restricts, so no end by time and none when the file changed
    void sweepPrivateOrigins(const QHash<QString, qint64> &sharedSizes);
    struct PrivateOrigin { qint64 size = -1, mtimeMs = 0; QString infoHash, root; FileIdentity ident; };
    QHash<QString, PrivateOrigin> m_privateOrigins;   // canonical path -> the file as its private torrent had it
    QMultiHash<qint64, QString> m_privateBySize;      // size -> the paths of m_privateOrigins (made by indexPrivateOrigins)
    void indexPrivateOrigins();
    QString privateMatch(const QString &canonPath, qint64 size) const;   // the entry that is this file (by identity or hint)
    bool m_privateLoaded = false;
    // private-files.json is there and cannot be read, is damaged or of a later version: kept as it is, nothing written
    // over it, and the library makes no torrent of any file (which files came from private torrents is not known)
    bool m_privateFrozen = false;
    mutable bool m_privateMatchLogged = false;
    // [seed-611] step 2: why a torrent did not go on without its row, for Shared Files (bt_norow.cpp)
    struct EndedWithRow { QString other, root; bool folderOff = false; qint64 size = -1, mtimeMs = 0; };
    QHash<QString, EndedWithRow> m_endedWithRow;   // canonical path of a shared file -> why its torrent ended
    bool m_endedLoaded = false, m_endedFrozen = false;
    void loadEndedWithRow();
    void saveEndedWithRow();
    void noteEndedWithRow(const QStringList &shared, const QString &unshared);
    void sweepEndedWithRow();
    QHash<QString, QString> m_rowlessEnded;        // id -> its file that was deleted or changed (not noted as private)
    QSet<QString> m_confirmed;                    // ids the worker confirmed (torrentAdded emitted)
    QSet<QString> m_metaEmitted;
    bool m_restoring = false;
    Counts m_counts;
    QStringList m_userNodes, m_userTrackers;
    QHash<QString, qint64> m_lastChanged;
    QSet<QString> m_dirty;
    QElapsedTimer m_clock;
    QTimer m_changedTimer, m_cfgTimer, m_rateTimer;
    bool m_manualRates = false;
    int m_appliedDown = -1, m_appliedUp = -1;
    QNetworkAccessManager *m_nam = nullptr;
    // [diag-1]
    PluginDiagnostics m_sessionDiag;
    QHash<QString, TorrentDiag> m_torrentDiag;
    int m_announcePort = 0;
    // [lt-1] background: a file of the library: lowest priority, one at a time, after the library's own
    // hashing, and the library's gate holds for it (pause, speed limit, slower while downloads run)
    bool startSeed(const QString &path, QString *error, bool background);
    std::shared_ptr<HashGate> m_gate;
    std::shared_ptr<HashGate::Job> m_gateJob = std::make_shared<HashGate::Job>(true);
    QThreadPool m_hashPool, m_libraryPool;
    std::shared_ptr<std::atomic<bool>> m_cancelHashing = std::make_shared<std::atomic<bool>>(false);
};

} // namespace bt
} // namespace mx

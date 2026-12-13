// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX: the libtorrent session worker. Lives in its own QThread; owns the lt::session and
// makes every (potentially blocking) libtorrent call. Talks to the main-thread facade only through
// queued invocations on the sink object. Private to mxnet_bt.
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/fwd.hpp>
#include <libtorrent/torrent_handle.hpp>
#include <libtorrent/torrent_status.hpp>

#include "bt_common.h"
#include "bt_pacing.h"
#include "bt_up_memory.h"
#include "mx/plugin.h"

namespace mx {
namespace bt {

// [iss-9] a library seed of the last session that libtorrent got after init() (see WorkerSink::wLibraryBatch())
struct RestoredSeed {
    TorrentSnapshot snap;
    std::shared_ptr<const lt::torrent_info> ti;
    QString seededPath;
    QString recordId;   // the id its record had (another one only when the record held another torrent)
};

// What the worker reports to the facade (all calls arrive queued on the main thread).
class WorkerSink {
public:
    virtual ~WorkerSink() = default;
    virtual void wTorrentAdded(const TorrentSnapshot &snap, const QString &seededPath) = 0;
    // [iss-9] a library seed comes with libtorrent's torrent_info instead of a copy of its piece hashes
    // [iss-12] decide: the names of its files are not decided yet; it downloads nothing until Worker::decideNames()
    virtual void wTorrentMetadata(const QString &id, const QByteArray &pieceHashes, const TorrentSnapshot &snap,
                                  const std::shared_ptr<const lt::torrent_info> &ti, bool decide = false) = 0;
    // [iss-12] the names decideNames() gave are in effect and it downloads; text: the files that got free names
    // (empty: none)
    virtual void wNamesDecided(const QString &id, const TorrentSnapshot &snap, const QString &text)
    { Q_UNUSED(id) Q_UNUSED(snap) Q_UNUSED(text) }
    // [iss-9] The library seeds of the last session come with init() as snapshots of their records only
    // (wTorrentAdded: torrents() and their uploads are right at once); libtorrent gets them afterwards, a
    // batch at a time, and each batch ends with this: the full snapshots, and (seeded path, id) of those
    // that do not come (a bad record: as at the start, they go without a torrentRemoved)
    virtual void wLibraryBatch(const QList<RestoredSeed> &seeds, const QList<QPair<QString, QString>> &notRestored)
    { Q_UNUSED(seeds) Q_UNUSED(notRestored) }
    virtual void wSnapshots(const QList<TorrentSnapshot> &snaps) = 0;
    virtual void wPieces(const QString &id, const QList<int> &finished, const QList<int> &failed) = 0;
    // [str-1] the bytes of these verified pieces are in the torrent's files
    virtual void wPiecesOnDisk(const QString &id, const QList<int> &pieces) { Q_UNUSED(id) Q_UNUSED(pieces) }
    // [safe-1] everything verified of the torrent is written to its files
    virtual void wFlushed(const QString &id) { Q_UNUSED(id) }
    virtual void wTorrentFinished(const TorrentSnapshot &snap) = 0;   // fresh snapshot
    virtual void wTorrentRemoved(const QString &id) = 0;
    virtual void wTorrentError(const QString &id, const QString &text) = 0;
    // [engine-3] move_storage finished (ok → path is the new save path)
    virtual void wStorageMoved(const QString &id, const QString &path, bool ok, const QString &error)
    { Q_UNUSED(id) Q_UNUSED(path) Q_UNUSED(ok) Q_UNUSED(error) }
    virtual void wTrackers(const QString &id, const TorrentTrackers &trackers) { Q_UNUSED(id) Q_UNUSED(trackers) }   // [trk-1]
    // [iss-12] renameFiles() ended: ok, or why the old names were kept; snap = the torrent as it is now
    virtual void wRenamed(const QString &id, bool ok, const QString &error, const TorrentSnapshot &snap)
    { Q_UNUSED(id) Q_UNUSED(ok) Q_UNUSED(error) Q_UNUSED(snap) }
    virtual void wStatus(const NetworkStatus &st, int dhtNodes) = 0;
    virtual void wUploads(const QList<TransferInfo> &changed, const QStringList &finished) = 0;
    virtual void wLog(const QString &text) = 0;
    // [glue-3] wire = peer traffic + DHT + tracker bytes since the last call; payload = file data
    virtual void wAccount(qint64 wireDown, qint64 wireUp, qint64 payloadDown, qint64 payloadUp) = 0;
    virtual void wWaiting(qint64 down, qint64 up) { Q_UNUSED(down) Q_UNUSED(up) }   // [bw-2] bytes queued for the rate limit
    virtual void wAccountDiscovery(qint64 down, qint64 up) { Q_UNUSED(down) Q_UNUSED(up) }   // [bw-2] DHT + trackers
    // [diag-1] connection test counters, once a second with the snapshots
    virtual void wDiag(const QHash<QString, TorrentDiag> &torrents, const PluginDiagnostics &session)
    { Q_UNUSED(torrents) Q_UNUSED(session) }
};

// Thread-agnostic helpers (no session calls).
QByteArray v1PieceHashes(const lt::torrent_info &ti);                     // 20 bytes per piece; empty for v2-only
TorrentSnapshot snapshotFromParams(const lt::add_torrent_params &atp, const Record &rec);

struct AddRequest {
    QString id;
    std::shared_ptr<lt::add_torrent_params> atp;   // fully prepared (save_path, flags, priorities...)
    Record rec;
    QByteArray torrentFile;                         // raw .torrent to persist (may be empty)
    QList<int> wantedFiles;
    bool held = false;                              // [i2p-1] added when releaseTorrent() says so
    QString namesText;                              // [iss-12] the files that got free names (the engine is told after the add)
};

class Worker : public QObject {
    Q_OBJECT
public:
    Worker(QObject *sinkObject, WorkerSink *sink, const QString &dataDir);
    ~Worker() override;

    // ---- all of these run in the worker thread (posted by the facade)
    void init(const Config &cfg, const QStringList &userNodes, const QStringList &userTrackers);
    void goOnline(const Config &cfg);
    void goOffline(int timeoutMs);                 // save everything, then take the session offline
    // [safe-1] the safe quit, first step: the session stops transferring, every torrent's resume
    // data is requested (written after its files were synced); no wait. quitSaving() (any thread):
    // requests of this step are still outstanding
    void beginOffline();
    bool quitSaving() const { return m_quitSaving.load(); }
    void armQuitSaving() { m_quitSaving = true; }   // any thread: beginOffline() was posted
    // save everything + destroy the session. [i2p-3] The session gets endLimitMs to end (stop announces, its
    // threads); past it, it is left to end by itself and false is returned: an I2P router that hangs must not keep
    // OctoMX from closing. Everything was saved before (the resume data, as long as timeoutMs allows)
    bool teardown(int timeoutMs, int endLimitMs = kSessionEndMs);
    static constexpr int kSessionEndMs = 10000;
    void applyConfig(const Config &cfg);
    void setRateLimits(int downBps, int upBps);
    void setUserNodes(const QStringList &nodes, const QStringList &trackers);
    void addDhtNode(const QString &host, int port);

    void addTorrent(const AddRequest &req);
    void releaseTorrent(const QString &id);        // [i2p-1]
    void setI2pAlso(const QString &id, bool also); // [i2p-1]
    void mergeTrackers(const QString &id, const std::vector<std::string> &trackers, bool link);
    void requestTrackers(const QString &id);   // [trk-1] -> wTrackers
    void editTrackers(const QString &id, const TrackerEdit &edit);
    void removeTorrent(const QString &id, bool deleteFiles, bool quiet = false);   // [i2p-1] quiet: its trackers are not told
    // [net-3] the upload rows of a torrent end now with this reason (it stops being offered)
    void endUploads(const QString &id, const TypedText &why);
    // [net-3] the Library's shared files (canonical paths): a finished torrent whose shared file left
    // the list stops seeding ("not shared"), and seeds again once all of them are back
    void applySharing(const QSet<QString> &sharedPaths);
    void pauseTorrent(const QString &id);
    void resumeTorrent(const QString &id);
    // [iss-5] the user pauses the seeding of a finished torrent, or lets it seed again (Record::seedPaused)
    void setSeedingPaused(const QString &id, bool paused);
    void setWantedFiles(const QString &id, const QList<int> &indexes);
    void setPriority(const QString &id, int priority);
    void recheck(const QString &id);
    void moveStorage(const QString &id, const QString &dir);   // [engine-3]
    // [iss-12] bt_rename.cpp: rename files on the disk (index -> path relative to the save folder), one after the
    // other, all or nothing (-> wRenamed; quiet: a rename a stop cut, finished at the next start, without an answer);
    // a library seed whose shared file was renamed to `to` (the same folder) seeds it under that name
    void renameFiles(const QString &id, const QMap<int, QString> &paths, bool quiet);
    void followSeed(const QString &id, const QString &to);
    // [iss-12] the names the facade decided for a torrent held at its metadata (index -> path relative to the save
    // folder, only the files that get a free name; text: what the engine is told, empty when nothing changed)
    void decideNames(const QString &id, const QMap<int, QString> &freeNames, const QString &text);
    void reannounce(const QString &id);
    void reserve(const QString &id, const QList<int> &pieces, bool reserve);
    // [dl-1] sequential_download flag + top priority for the head / tail band pieces of each wanted file
    void setOrder(const QString &id, bool sequential, bool firstLast);
    // [str-1] streaming: deadlines / top priority for the pieces players wait for (restrict: nothing
    // else is fetched); a torrent saved below the cache folder fetches nothing until it is told
    void setStream(const QString &id, const QList<QPair<int, int>> &pieces, bool restrict, int mode);
    void setStreamCacheDir(const QString &dir) { m_streamDir = dir; }
    bool inStreamCache(const QString &savePath) const;
    // keep idle connections to seeds while a stream fetches only what is read, or a torrent is held with its
    // metadata until its names are decided
    void applyStreamPeers();
    // [str-1] libtorrent verifies a piece from its memory and writes it to the file afterwards: a
    // piece is read back (read_piece) and compared with the files until they hold it
    void confirmOnDisk(const QString &id, const QList<int> &pieces);
    // [safe-1] libtorrent's write queue of the torrent runs empty (flush_cache), then wFlushed
    void flush(const QString &id);
    void inject(const QString &id, int piece, const QByteArray &data);
    void addPeer(const QString &id, const QString &endpoint);
    void banPeerAddress(const QString &address);

    static QString torrentsDir(const QString &dataDir) { return dataDir + QStringLiteral("/torrents"); }
    static constexpr int kLibraryBatch = 64;   // [iss-9]
    int addedInInit() const { return m_addedInInit.load(); }   // [iss-9] torrents init() handed to libtorrent (tests)
    qint64 pieceFlushSteps() const { return m_pieceFlushSteps.load(); }   // [iss-9] torrents looked at for piece events (tests)

private:
    struct Inject {
        QByteArray data;
        int retries = 0;
    };
    struct UpRow {
        TransferInfo info;
        qint64 lastActiveMs = 0;
        qint64 lastTotal = 0;     // libtorrent's per-connection counter at the last refresh
        qint64 base = 0;          // bytes of earlier connections of the same peer (address)
        bool peerSeed = false;    // the peer has the whole torrent now
        int peerProgressPpm = 0;  // the peer's own completion at the last refresh
        int peerRateBps = 0;      // how fast we were sending to it then
        qint64 lastSeenMs = 0;    // the last refresh that saw the peer connected
        qint64 lastWantedMs = 0;  // [iss-1] the last refresh that saw the peer interested in our pieces
        bool announced = false;
    };
    struct Torrent {
        QString id;
        lt::torrent_handle h;
        bool inSession = false;
        std::shared_ptr<lt::add_torrent_params> later;   // [i2p-1]
        Record rec;
        std::shared_ptr<const lt::torrent_info> ti;
        std::vector<lt::download_priority_t> filePrio;
        QList<int> pendingWanted;        // wanted indexes to apply once metadata is known
        // [bundle-1] files this session made wanted (a widening, Select Files) that were not on the disk then, with the
        // folders that were missing for them (deepest first): only such a file is removed when it is unwanted holding
        // nothing, never a file of the user's (a torrent seeded in place, "Open Torrent File To" onto existing data)
        std::map<int, QStringList> madeWanted;
        std::vector<lt::tcp::endpoint> pendingPeers;   // addPeer() before the torrent was in the session
        std::vector<std::function<void()>> pendingOps; // commands issued before add_torrent_alert
        std::set<int> reserved;
        // [lt-1] libtorrent 2.1 verifies a piece in its memory and writes it afterwards: a verified piece is
        // told (finished, have, the download is finished) only once the files hold it, whoever is told reads them
        std::set<int> unwritten;
        bool checkRunning = false;       // [iss-5] a check runs: the pieces it finds were read from the files
        std::set<int> fenced;            // of them: written when flush number fenceAt is done
        int flushesAsked = 0, flushesDone = 0, fenceAt = 0;
        qint64 fenceMs = 0;
        bool wroteAll = false;           // the last verified piece was written: maybe the torrent is finished
        bool saveAfterFlush = false;     // [lt-1] quit: everything is written first, then the resume data
        std::set<int> unsynced;          // [lt-1] finished since the files holding them were last synced
        bool syncAll = true;             // ... or not known: every file is synced with the next resume data
        // [eng-1] the files synced for syncAll during this check: a save in the middle of a check synced them, the save
        // after it (torrent_checked raises syncAll again) syncs only the others; emptied when the check is over and
        // whenever syncAll is raised for another reason (the files may hold data not synced since)
        QSet<QString> syncedInCheck;
        bool inCheck = true;             // [eng-1] from the add (a recheck, a check of libtorrent's own) to torrent_checked
        // [eng-1] restored from resume data libtorrent accepted: the pieces it claims were synced before it was
        // written ([safe-1], writeResume()), so the check at the add finds nothing to sync (no syncAll then)
        bool resumeTrusted = false;
        std::vector<bool> replayed;      // restored from resume data: libtorrent re-posts piece_finished for these at load
        std::map<int, Inject> injected;  // waiting for piece_finished / hash_failed
        std::map<int, QByteArray> held;  // injected while checking files
        lt::torrent_status st;
        bool haveStatus = false;
        qint64 uploadedAtStart = 0;      // [ui-l] uploaded before this session (from the resume data)
        bool finishedReported = false;
        bool metadataReported = false;
        bool torrentFileWritten = false;
        bool removing = false;
        bool quiet = false;         // [i2p-1]
        bool deleteFiles = false;
        bool sharingChecked = false;     // [net-3] compared with the last shared list
        qint64 lastSeedLookMs = 0;       // [net-3] status refreshed for the seeding time limit
        QList<TransferSource> sources;
        QList<TransferSource> channels;  // [engine-4] DHT / trackers / PEX / web seeds (TorrentSnapshot::channels)
        QList<TransferSource> trackerRows;
        QStringList webSeeds;   // refreshed with the tracker rows
        qint64 lastTrackersMs = 0;
        std::optional<QList<Tracker>> trackersBefore;   // [trk-1] what the link or the .torrent came with (read once)
        qint64 lastResumeMs = 0;
        qint64 nextDhtAskMs = 0;         // [lt-1] findPeersNow()
        int dhtAsks = 0;
        bool resumeDirty = false;
        QList<int> pieceDone, pieceFail; // batched for the sink
        // [diag-1] connection test counters
        TorrentDiag diag;
        int encPeers = 0, plainPeers = 0, utpPeers = 0;   // [enc-1] connected peers by encryption / transport
        QHash<QString, TrackerDiag> trk;  // by announce URL: what the tracker alerts said
        // [dl-1] download order (set by the engine each session, not persisted here)
        bool seqOrder = false;
        bool firstLast = false;
        // [ver-1] checks of the files that ended (TorrentSnapshot::checksDone); a paused torrent that is
        // rechecked runs for the check only and is paused again when it ends
        int checksAsked = 0, checksDone = 0;
        bool pauseAfterCheck = false;
        bool recheckOfFinished = false;   // the recheck began on a finished torrent
        std::set<int> bandPieces;         // pieces raised to top priority by firstLast
        // [str-1] streaming (set by the engine each session, never persisted)
        bool streamOn = false, streamRestrict = false;
        std::set<int> streamPieces;
        // verified pieces whose bytes are being compared with the files, and those that matched
        // (batched for the sink)
        struct OnDisk { int tries = 0; qint64 askedMs = 0; };
        std::map<int, OnDisk> onDiskAsk;
        int onDiskLate = 0;   // pieces that were verified before their file held them
        QList<int> pieceOnDisk;
        // [ui-i] pieces in libtorrent's download queue with a block requested / being written
        // (TorrentSnapshot::downloading), refreshed with every status update
        QBitArray downloading;
        // [iss-12] a rename that runs (bt_rename.cpp): one file after the other
        struct Renaming {
            std::vector<std::pair<int, QString>> todo;   // index, new path ('/' separators)
            std::vector<std::pair<int, QString>> done;   // index, the path it had (an undo goes back to it)
            QMap<int, QString> before;                    // Record::names when it began
            QStringList oldPaths;                          // folders of these may be left empty
            QStringList newPaths;                          // ... and of these (made for the rename, a failure left them empty)
            QStringList stuck;                             // an undo that failed for these files
            QString error;
            int inFlight = -1;
            int crashAfter = -1;                           // test seam (MX_TEST_RENAME_CRASH_AFTER)
            bool undoing = false, quiet = false;
            // the torrent is paused while its files move (no peer reads or writes a file between our rename
            // on the disk and libtorrent taking the new name); it runs again afterwards as before
            bool heldPause = false, wasAuto = false, waitingPause = false;
            bool cut = false;                              // stopped in the middle: the next start finishes it
            std::vector<std::function<void()>> after;      // asked for while it ran (remove, move, check, pause, ...)
            QStringList logValues;                         // the names of the files and folders (marked in the log)
        };
        std::shared_ptr<Renaming> renaming;
        bool renamePending = false;   // [iss-12] the rest of a rename a stop cut runs once it is in the session
        // [iss-12] its metadata is here and the names of its files are not decided (Record::namesDecided): every
        // file has priority 0 in libtorrent, what would raise one waits (deferNames); `naming`: decideNames() moves
        // libtorrent's mapping of the files (the save path to an empty folder `stage` and back, so that no file on
        // the disk is touched), 1 and 2 = the move that libtorrent confirms next
        bool namesHeld = false;
        bool prioGiven = false;   // [iss-12] got its priorities at the end of decideNames(): the resume data takes filePrio
        // -1: a step failed: it stays held, the steps run again (retryNames(): a few timed tries, Resume, the next start)
        int naming = 0;
        int namingTries = 0;      // timed tries after a failure
        int namingSeam = 0;       // the test seam of namingStep()
        QString stage, namingText;
        QString namingError;      // why it waits (the row's error text until the steps succeed)
        QMap<int, QString> namingChanges;
        lt::info_hash_t waitIh;   // [iss-12] in m_namesWait (see NamesWait) from its add until its names are in effect
        bool inNamesWait = false;
        bool recountAfterNames = false;   // see recountPeers
    };

    void post(std::function<void()> fn);
    void scheduleAlerts();
    void drainAlerts();
    void handleAlert(lt::alert *a);
    void tick();                                   // 1 Hz
    void periodicSave();                           // 30 s
    void saveSessionState();
    int saveAllResume(int timeoutMs, bool flush);  // returns number saved
    void flushPieceEvents();
    Torrent &notePieces(Torrent &t);   // [iss-9] before adding to its pieceDone, pieceFail or pieceOnDisk
    QSet<QString> m_pieceEvents;       // [iss-9] ids of the torrents that have some
    std::atomic<qint64> m_pieceFlushSteps{0};

    Torrent *find(const QString &id);
    // true if the command was queued because the torrent is not in the session yet
    bool defer(Torrent *t, std::function<void()> op);
    Torrent *find(const lt::torrent_handle &h);
    void loadPersisted();
    // [iss-9] the library seeds of the last session: after init(), kLibraryBatch at a time, each batch when
    // libtorrent has added the one before
    struct RecordFiles {   // a record's resume data and .torrent, read beforehand (side by side)
        QByteArray resume, torrent;
        bool torrentExists = false;
    };
    bool restoreRecord(Record rec, bool haveRecord, QList<TorrentSnapshot> *snaps, const RecordFiles *files = nullptr);
    void scheduleLibraryBatch();
    void restoreLibraryBatch();
    void libraryBatchLanded();
    std::deque<Record> m_libQueue;
    QSet<QString> m_libPendingIds;   // record ids in the queue (one removed meanwhile is not there any more)
    QSet<QString> m_libInFlight;     // added from the queue, their add alert is not here yet
    std::atomic<int> m_addedInInit{0};
    int m_libTotal = 0, m_libDone = 0;
    qint64 m_libStartMs = 0, m_libBatchMs = 0;
    bool m_libBatchPosted = false;
    void persistRecord(const Torrent &t);
    // [i2p-1] about to run in the normal session (libtorrent announces at once): no longer "never run", on the disk first
    void noteRunsOpenly(Torrent &t, const lt::add_torrent_params *atp = nullptr);
    void deletePersisted(const QString &id);
    void requestResume(Torrent &t, bool infoDict = true);
    // [lt-1] a library file seeded as a torrent: nothing of it needs to survive a crash (its record, its
    // .torrent and "it is a seed" say all; the library hashes it again when they are lost). There can be
    // thousands: they cost no disk sync and no resume data
    static bool librarySeed(const Torrent &t) { return !t.rec.seededPath.isEmpty(); }
    void runAgain(Torrent &t);                     // [bt-defaults] resume: the user's torrents in libtorrent's queue, a library seed outside it
    void askFlush(Torrent &t);                     // [lt-1] flush_cache(), counted
    void fence(Torrent &t);                        // [lt-1] ... which tells when everything verified until now is written
    void onFlushed(Torrent &t);                    // [lt-1]
    void checkWritten();                           // [lt-1] which verified pieces are in the files now
    void saveForQuit(Torrent &t);                  // [lt-1]
    // [lt-1] what the library seeds uploaded, ever: one small file for all of them (one sync, and only when
    // something was uploaded since), because they have no resume data of their own
    void saveSeedUploads(bool exact);              // exact: asks libtorrent (quit); else the last status
    QHash<QString, qint64> m_seedUploads;          // torrent id → bytes
    QSet<QString> m_droppedSeeds;                  // a crash took their record: their count goes on when seeded again
    bool m_seedUploadsDirty = false;
    void findPeersNow(Torrent &t, qint64 nowMs);   // [lt-1] a download without peers asks the DHT itself
    void checkListening(qint64 nowMs);             // [lt-1] nothing listens: another port
    void writeResume(const lt::add_torrent_params &p);
    // [iss-12] bt_rename.cpp
    void applyNamesAt(Torrent &t, lt::add_torrent_params &atp);   // at every add: each file under the name it is found under
    QString torrentName(const Torrent &t) const;                  // the name shown (renamed: the one on the disk)
    void noteNames(const Torrent &t, TorrentSnapshot &s) const;   // renamed files and name in a snapshot
    void renameNext(Torrent &t);
    void renameFailed(Torrent &t, const QString &why);
    bool afterRename(Torrent *t, std::function<void()> op);   // true: op runs once the rename ended
    void onFileRenamed(const lt::torrent_handle &h, int index, const QString &newName, const lt::error_code *ec);
    void finishRename(Torrent &t);
    // [iss-12] the paths the other torrents of this session use (a user rename is refused onto them)
    QSet<QString> otherTorrentFiles(const Torrent *self, bool caseSensitive, QSet<QString> *folders = nullptr) const;
    QHash<QString, QString> m_namesText;                          // the files that got free names before the add (told after it)
    void holdForNames(Torrent &t, lt::add_torrent_params &atp);   // a torrent whose names are not decided: nothing downloads
    void restoreNamesState(Torrent &t, lt::add_torrent_params &atp);   // at the start: held again, or the files it wanted
    std::vector<lt::download_priority_t> wantedPriorities(const Torrent &t) const;   // Record::wantFiles as priorities
    bool deferNames(Torrent *t, std::function<void()> op);       // true: op runs once its names are decided
    void namingStep(Torrent &t, bool ok, const QString &why);    // a move of decideNames() ended (storage_moved...)
    void startNaming(Torrent &t);                                 // the first move of the steps (also a try again)
    void retryNames(const QString &id, bool now);                 // a failed step: again now (Resume) or after a pause
    void namesApplied(Torrent &t);                                // decideNames() is in effect: it downloads
    void leaveNamesWait(Torrent &t);                              // see NamesWait
    void removeStage(Torrent &t);                                 // the folder of the steps, only if it is empty
    void recountPeers();                                          // every torrent's list of peers counts its candidates again
    void writeTorrentFileNow(Torrent &t);                         // the .torrent of a held torrent at its metadata
    void onMetadata(Torrent &t);
    // the priorities its metadata brings in (wanted files, stream, ...); given: the file priorities just given (libtorrent
    // reports them only after a disk job)
    void metadataPriorities(Torrent &t, const std::vector<lt::download_priority_t> *given = nullptr);
    // [iss-4] bt/autoTrackers: what the torrent lacks of the list, in a tier after its own trackers (never a private torrent,
    // never one only over I2P, never one the user removed); for all torrents when the list changed against `old`
    void applyAutoTrackers(Torrent &t);
    void applyAutoTrackersToAll(const QStringList &old);
    void applyWanted(Torrent &t, const QList<int> &indexes);
    void applyStreamPriorities(Torrent &t, bool force = false);   // [str-1] every piece by naturalPiecePriority()
    void askOnDisk(Torrent &t, int piece);                         // [str-1]
    void readForOnDisk(const QString &id, int piece);
    bool pieceIsInFiles(const Torrent &t, int piece, const char *data, int size) const;
    void applyReservations(Torrent &t);
    void applyFirstLast(Torrent &t);   // [dl-1] after anything that rewrites piece priorities
    lt::download_priority_t naturalPiecePriority(const Torrent &t, int piece) const;
    bool reallyFinished(const Torrent &t) const;
    void checkFinished(Torrent &t);
    void enforceSeedLimits(Torrent &t);
    void flushHeld(Torrent &t);
    TorrentSnapshot makeSnapshot(Torrent &t, bool withFiles = true);
    void refreshQueue(Torrent &t);   // [ui-i]
    void refreshPeers(Torrent &t, qint64 nowMs, QList<TransferInfo> &upChanged, QSet<QString> &seenUp);
    void refreshChannels(Torrent &t, qint64 nowMs, const std::vector<lt::peer_info> &peers);   // [engine-4]
    void sweepUploads(qint64 nowMs, const QSet<QString> &refreshedTorrents, const QSet<QString> &seenUp,
                      QList<TransferInfo> &upChanged);
    void updateStatus();
    void applySettingsNow();
    lt::settings_pack currentPack() const;
    void applyPeerClassFilter();
    void applyIpFilter();
    void wakeTorrent(Torrent &t);
    void refreshSoon(const QString &id);
    void diagAlert(lt::alert *a);                  // [diag-1]
    void postDiag();                               // [diag-1]   // re-read status shortly after async priority changes    // reconnect after leaving libtorrent's finished state (see .cpp)

    QPointer<QObject> m_sinkObj;
    WorkerSink *m_sink;
    QString m_dataDir;
    QString m_streamDir;   // [str-1]
    bool m_streamPeersKept = false;
    std::unique_ptr<lt::session> m_ses;
    Config m_cfg;
    bool m_online = false;
    std::atomic<bool> m_quitSaving{false};   // [safe-1]
    int m_port = 0;              // configured/derived port for listen_interfaces
    int listenPortFor(const Config &cfg);   // [lt-1] the configured port, or a random one that works
    bool m_listenFailed = false;
    qint64 m_listenSinceMs = 0;  // [lt-1] listening since / last try of another port
    int m_downBps = 0, m_upBps = 0;
    QStringList m_userNodes, m_userTrackers;
    std::map<QString, Torrent> m_t;
    QSet<QString> m_sharedPaths;   // [net-3] the last shared list (canonical paths)
    bool m_haveSharing = false;
    void checkSharing(Torrent &t);
    std::unordered_map<lt::torrent_handle, QString> m_byHandle;
    std::map<QString, UpRow> m_up;
    UpMemory m_upMem;   // [iss-1] ids of the upload rows, counts of ended ones (bounded, see bt_up_memory.h)
    std::atomic<bool> m_alertsPending{false};
    QTimer *m_tick = nullptr;
    QTimer *m_statsTimer = nullptr;   // [bw-2] session stats every 100 ms
    QTimer *m_saveTimer = nullptr;
    QTimer *m_stateTimer = nullptr;
    QTimer *m_writtenTimer = nullptr;   // [lt-1]
    QElapsedTimer m_clock;
    // network status
    QSet<QString> m_listen;      // "ip:port" tcp listen sockets
    int m_listenPort = 0;
    QString m_externalIp;
    int m_dhtNodes = 0;
    bool m_incoming = false;
    qint64 m_lastRecv = -1, m_lastSent = -1, m_lastStatsMs = 0;
    qint64 m_lastRecvPayload = 0, m_lastSentPayload = 0;
    int m_idxRecvPayload = -1, m_idxSentPayload = -1;
    int m_idxDhtIn = -1, m_idxDhtOut = -1, m_idxTrackerIn = -1, m_idxTrackerOut = -1; // [glue-3]
    int m_idxLimDownBytes = -1, m_idxLimUpBytes = -1;   // [bw-2] bytes waiting for the rate limit
    int m_idxDownPeers = -1, m_idxUpPeers = -1;         // [bw-2] peers with requests outstanding
    std::shared_ptr<PacingState> m_pacing = std::make_shared<PacingState>();
    std::shared_ptr<NamesWait> m_namesWait = std::make_shared<NamesWait>();   // [iss-12]
    int m_upPeers = 1;
    qint64 m_lastOtherRecv = 0, m_lastOtherSent = 0;   // [bw-2] DHT + tracker counters
    int m_appliedSendBuf = -1;
    void updatePacingPeers(int downPeers, int upPeers, qint64 recvBytes);
    qint64 m_pacingSinceMs = -1, m_pacingRecv0 = 0;
    qint64 m_lastWireRecv = -1, m_lastWireSent = 0;
    int m_rateDown = 0, m_rateUp = 0;
    int m_idxDhtNodes = -1, m_idxRecv = -1, m_idxSent = -1, m_idxIncoming = -1;
    int m_resumePending = 0;     // outstanding save_resume_data requests
    QSet<QString> m_banned;
    // [diag-1] connection test
    QString m_listenError;
    int m_listenErrorPort = 0;
    std::vector<qint64> m_incomingMs, m_incomingUtpMs;   // accepted incoming connections (last 15 min)
    int m_connectOk = 0, m_connectFailed = 0;
    int m_idxDhtMsgIn = -1;
    qint64 m_dhtMsgIn = 0;
    QHash<QString, PortMapping> m_ownMaps;   // libtorrent's own mappings ("TCP/6881")
};

} // namespace bt
} // namespace mx

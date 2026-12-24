// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX core: the shared-files library: LibraryService (UI) + LibraryAccess (plugins).
//
// * Shared folders and exclusions are persisted in the DB (shared_folders, library_excluded).
//   The incoming directory is shared implicitly while transfers/shareCompleted is on.
// * Scanning walks the folders in a worker thread; the hash cache (library_files, keyed by
//   path+size+mtime) is consulted there, so unchanged files are never re-hashed.
// * New/changed files are hashed by mxhash::MultiHasher (ed2k + part hashes, AICH, SHA-1, TTH,
//   SHA-256) on background threads (library/hashThreads), with best-effort audio metadata.
// * [hash-1] Hashing the shares must not be felt: the threads run behind everything else (CPU and disk,
//   mx/background.h) and ask mx/hash_gate.h between two blocks, which pauses them (library/hashPaused),
//   slows them while the engine downloads or checks (library/hashGiveWay) and keeps the speed limit
//   (library/hashLimit). Files somebody waits for (requestHash) have a pool of their own and never wait.
// * QFileSystemWatcher + a periodic timer (library/rescanIntervalMin) trigger rescans.
// * sharedFilesUpdated() (debounced 2 s) carries the list of HASHED files; the NetworkManager
//   forwards it to every plugin's setSharedFiles().
// * LibraryAccess methods are thread-safe (plugins may call read() from their own threads).
#pragma once

#include <QtCore/QRegularExpression>

#include <QtCore/QElapsedTimer>
#include <QtCore/QFileSystemWatcher>
#include <QtCore/QFutureWatcher>
#include <QtCore/QHash>
#include <QtCore/QMutex>
#include <QtCore/QPointer>
#include <QtCore/QReadWriteLock>
#include <QtCore/QSet>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

#include "mx/plugin.h"
#include "mx/services.h"

#include "mx/hash_gate.h"
#include "mx/file_fate.h"
#include "mx/file_identity.h"

namespace mx {

class Database;
class LibraryDao;
class PublishView;

class Library : public LibraryService, public LibraryAccess {
    Q_OBJECT
public:
    Library(Settings *settings, Database *db, QObject *parent = nullptr);
    ~Library() override;

    void start();                       // load folders from the DB, first scan, timers, watcher
    void stop(int waitMs = 3000);       // cancel hashing and wait for the workers
    // Test helper: process events until no scan/hash work is pending (or timeout). True if idle.
    bool waitIdle(int timeoutMs);

    // ---- LibraryService
    QList<SharedFolder> folders() const override;
    void addFolder(const QString &path, bool recursive = true) override;
    void removeFolder(const QString &path) override;
    void rescan() override;
    QList<SharedFile> files(const QString &folder = QString()) const override;
    int fileCount() const override;
    qint64 totalBytes() const override;
    bool isScanning() const override;
    QString scanStatus() const override;
    QString hashingNote() const override;             // [hash-1] "paused", "slower while downloads run"
    void unshareFile(const QString &path) override;   // a file or a whole sub-directory
    void forgetPaths(const QStringList &paths) override;   // [ui-j] deleted from the disk
    // [pubview] where a shared file is really published, through the core's PublishView (RealCore sets it;
    // without one, as in the library's own tests, the answers are empty: not known)
    QList<PublishInfo> publishInfo(const QString &path) const override;
    QList<PublishTotals> folderPublishInfo(const QString &folder) const override;
    QDateTime folderPublishCountedAt(const QString &folder) const override;
    void setPublishView(PublishView *view);
    // [net-611] networks switched off for folders (mx/folder_nets.h). The choices live here: stored in the kv table
    // (ns "folderNets"), stamped on every entry (SharedFile::netsOff), kept while they restrict something: a choice
    // goes only when its folder is really deleted on a drive that is there, or when no shared folder holds it any
    // more. A folder renamed or moved outside OctoMX is found again by its identity (volume and file id).
    FolderNets folderNets() const override { return m_nets; }
    void setFolderNet(const QStringList &folders, Net n, bool on) override;
    bool forgetsWithFolder(const QString &folder) const override;
    quint32 netsOffAt(const QString &path) const { return m_nets.offAt(normPathOf(path)); }   // main thread
    QString netSetAt(const QString &path, Net n) const { return m_nets.setAt(normPathOf(path), n); }   // main thread
    static QString normPathOf(const QString &path);   // the library's spelling of a path
    // [net-611] what one network may see (deny: FolderNets::bit of it; 0: everything). Thread-safe like the
    // LibraryAccess calls; NetLibrary (core/net_library.h) is the view each network gets
    QList<SharedFile> sharedFilesFor(quint32 deny) const;
    bool findByHashFor(const FileHashes &h, SharedFile *out, quint32 deny) const;
    QByteArray readFor(const FileHashes &h, qint64 offset, qint64 length, quint32 deny);
    QList<QByteArray> ed2kPartHashesFor(const FileHashes &h, quint32 deny) const;
    QList<QByteArray> aichPartHashesFor(const FileHashes &h, quint32 deny) const;   // [aich-615]
    bool partialRangesFor(const FileHashes &h, QList<QPair<qint64, qint64>> *have, quint32 deny) const;
    QList<SharedFile> partialSharesFor(quint32 deny) const;
    bool offHereFor(const FileHashes &h, quint32 deny) const;
    // [net-611] the drive side of "deleted or away" (mx::fileFate), a seam for tests; default: the system's
    void setFateProbe(const mx::FateProbe &probe) { m_probe = probe; m_probeSet = true; }
    // [mine-614i] tests: called on the look's thread before it looks at a file a download let go of (it may block there)
    void setLookHookForTest(std::function<void(const QString &)> hook) { m_lookHook = std::move(hook); }
    int looksRunningForTest() const { return m_looksRunning; }
    // [glue-3] Shared File Types filter (settings library/sharedTypes, otherExtensions,
    // shareUnlistedTypes), sub-folder exclusion, media folder suggestions
    QStringList sharedTypes() const override;
    void setSharedTypes(const QStringList &typeIds) override;
    QString otherExtensions() const override;
    void setOtherExtensions(const QString &extensions) override;
    void excludeFolder(const QString &path, bool excluded) override;
    QStringList excludedFolders() const override;
    QStringList suggestMediaFolders() const override;
    void setSuggestHomeFolders(bool on) { m_suggestHome = on; }   // [core-5] off for an isolated profile
    static QStringList standardMediaFolders();        // candidates (existing or not)
    bool typeAllowed(const QString &fileName) const;  // current Shared File Types filter

    // ---- LibraryAccess (thread-safe)
    QList<SharedFile> sharedFiles() const override;   // hashed files only
    bool findByHash(const FileHashes &h, SharedFile *out) const override;
    QByteArray read(const FileHashes &h, qint64 offset, qint64 length) override;
    QList<QByteArray> ed2kPartHashes(const FileHashes &h) const override;
    bool partialRanges(const FileHashes &h, QList<QPair<qint64, qint64>> *have) const override;   // [up-1]
    QList<SharedFile> partialShares() const override;   // [share-ed2k] round 2

    // ---- extras for the core / engine
    QList<QByteArray> aichPartHashes(const FileHashes &h) const override;   // [aich-615] now also LibraryAccess
    // [iss-9] The file files() lists under this path (the same spelling as QFileInfo::absoluteFilePath()),
    // hashed or not: one lookup instead of the whole list (the engine asks once per seeded file)
    bool sharedFileAt(const QString &path, SharedFile *out) const;
    // [del-611] whether the file at `path` is in a shared folder by its rules (shared or to be shared once the scan has
    // hashed it): what the clean-up of the stream caches never deletes. Main thread
    bool inSharedFolder(const QString &path) const;
    // [del-611] the same, by a shared folder that is `dir` or lies inside it (the user shared something inside that folder
    // on purpose, not a folder around it)
    bool inSharedFolderWithin(const QString &path, const QString &dir) const;
    // [del-611] the first scan of this run has not listed the shared folders yet (scanListed() comes when it has; the
    // hashing may go on after it). false with no shared folder
    bool listingPending() const { return !m_listedOnce && !effectiveFolders().isEmpty(); }
    // [iss-9] entries that files() and sharedFiles() went through since the start (tests count them)
    qint64 entriesListed() const { return m_listed.load(); }
    QStringList excludedPaths() const;
    void reshareFile(const QString &path);            // undo unshareFile
    // [iss-12] A file, or a folder with everything below it, was renamed on the disk (Rename... of a download):
    // its entries and cached hashes follow (nothing is read again), the networks get the new names at once.
    // Returns the files that moved (from -> to).
    QList<QPair<QString, QString>> renamePaths(const QString &from, const QString &to);
    // Hash a file now (front of the queue), whether shared or not; the result is cached in the DB
    // and reported with fileHashed(). Used by the engine on download completion. If the file lies in
    // a shared folder (or the shared incoming dir) it becomes shared.
    // [hash-1] A file that is in the shares under another spelling (a link, another case on Windows) is
    // not read a second time: fileHashed() comes for both spellings.
    void requestHash(const QString &path);
    // [engine] The caller already hashed `path` (e.g. the download engine's final verification
    // pass): store the result in the hash cache (path+size+mtime) and index it like requestHash()
    // would, without reading the file again.
    void addHashed(const QString &path, const FileHashes &hashes, const QList<QByteArray> &ed2kParts,
                   const QList<QByteArray> &aichParts);
    // Number of files actually read + hashed by this Library (cache hits not counted). For tests.
    int hashRuns() const { return m_hashRuns.load(); }
    int peakParallelHashes() const { return m_hashPeak.load(); }   // [set-1] most files hashed at once (tests)
    int hashingNow() const { return m_hashingNow.load(); }          // [del-611] files being read now (tests)
    // [iss-11] the library's tables for the memory line: files, their block hashes, files waiting to be hashed
    QList<MemoryUse> memoryUse() const;
    void recordUpload(const FileHashes &h, qint64 bytes);   // per-file statistics
    // The engine can expose the verified part of running downloads for serving:
    using PartialFinder = std::function<bool(const FileHashes &, SharedFile *)>;
    using PartialReader = std::function<QByteArray(const FileHashes &, qint64, qint64)>;
    void setPartialProvider(PartialFinder finder, PartialReader reader);
    // [up-1] for a running download: the byte ranges verified against its trusted hashes, and the
    // trusted eD2k part hash set its own parts are checked against (empty when it has none, or only a
    // provisional one). false = not a running download.
    using PartialDetails = std::function<bool(const FileHashes &, QList<QPair<qint64, qint64>> *, QList<QByteArray> *)>;
    void setPartialDetails(PartialDetails details);
    // [share-ed2k] round 2 every download whose verified data the partial provider serves (partialShares)
    using PartialLister = std::function<QList<SharedFile>()>;
    void setPartialLister(PartialLister lister);
    // [up-1] Files a running download is still writing (a torrent's payload in the shared incoming
    // folder, a part file in a shared folder). They are never hashed by the scan and never offered as
    // complete files (hashes over a half-written file, holes included, are wrong); the engine serves
    // their verified part through the partial provider instead. A directory covers everything under
    // it (a torrent's folder). Set by the engine whenever its downloads change.
    // [del-611] deleting: those of them a delete is to take (a subset): a read of one of them stops at once
    void setBusyPaths(const QSet<QString> &paths, const QSet<QString> &deleting = {});
    // [del-611] incomplete files OctoMX withholds, by their identity: never hashed or offered under any name (a folder
    // renamed or moved on the same drive). Only a file of one of their sizes is looked at for it (one lstat)
    // [net-611] also a weak identity (no birth time where the file system has none: FileIdentity::restricts). Given before
    // start() too (DownloadEngine::holdForLibrary), so that the first scan knows them
    void setHeldFiles(const QList<FileIdentity> &files);
    // [iss-47] B6 the files kept for shared folders that are offline (not there at the last look): not offered,
    // their hashes kept; offered again, without being read, when the folder is back
    QStringList offlineFiles() const;
    // [audit-611] the last scan was complete (core/profile_sweep.h): not cut short, every folder could be read, no
    // shared folder lost all of its files at once. Only then is anything forgotten that is not shared any more.
    bool lastScanComplete() const { return m_lastComplete; }
    QString lastScanGap() const { return m_lastGap; }      // why not (no names)
    // [audit-611] a scan went over every folder (not cut short) since the start; the folders whose files were not
    // known then (unreadable: what is below them is kept); and whether things
    // that cannot be told by a place (hash links, ed3k trees, totals without a path) may go: no such folder, or the
    // newest of them is so for 90 days
    bool lastScanWalked() const { return m_lastWalked; }
    QStringList unknownFolders() const;
    bool pathlessMayGo() const;
    bool isBusy(const QString &path) const;
    bool heldForDownload(const QString &path) const override;   // [mine-614b] busy (or just let go), shared by the rules, not for a delete
    // [hash-1] What the download engine is doing now: hashing the shares gives way to it
    void setEngineLoad(HashGate::Load load);
    std::shared_ptr<HashGate> hashGate() const override { return m_gate; }   // [lt-1]
    QStringList sharedFolderPaths() const override;                           // [share-gnut]
    bool scanComplete() const override { return pathlessMayGo(); }            // [audit-611] (mx/plugin.h)
    QList<SharedFile> awayFiles() const override;                             // [audit-611]
    HashGate::Load engineLoad() const { return m_load; }
    // The network plugins get the list again after at least this time when the last push took costMs
    // on the main thread (at most one per cent of it), and a change on the disk starts the next scan
    // after at least this time when the last scan took costMs.
    static int pushIntervalMs(qint64 costMs) { return int(qBound(qint64(2000), costMs * 100, qint64(300 * 1000))); }
    static int rescanDelayMs(qint64 costMs) { return int(qBound(qint64(3000), costMs * 10, qint64(600 * 1000))); }

signals:
    void sharedFilesUpdated(const QList<mx::SharedFile> &files);
    // [iss-47] B6 the files of shared folders that are not there now (offlineFiles()); comes before the
    // sharedFilesUpdated() that leaves them out, so a network can keep what it has for them
    void offlineFilesChanged(const QStringList &paths);
    void fileHashed(const mx::SharedFile &file);
    void scanFinished();
    void scanListed();   // [del-611] a scan listed the shared folders (every file in them has its entry, hashed or not)

private:
    struct Entry {
        SharedFile file;
        QList<QByteArray> ed2kParts;
        QList<QByteArray> aichParts;
        bool shared = true;            // false: hashed on request only (not in a shared folder)
        bool offline = false;          // [iss-47] B6 its shared folder is not there: kept, not offered, not indexed
    };
    struct ScanItem;
    struct ScanResult;
    struct HashResult;

    QList<SharedFolder> effectiveFolders() const;
    bool isUnderSharedFolder(const QString &path, const QList<QRegularExpression> *patterns = nullptr) const;
    void startScan();
    void onScanDone();
    void pumpHashQueue();
    bool deliverFromCache(const QString &path, bool priority);
    void startHashJob(const QString &path, bool prompt);       // [hash-1]
    HashResult hashNow(const QString &path, const HashGate::Job &job);   // on a hashing thread
    void store(const HashResult &r);
    void dequeue(const std::function<bool(const QString &)> &gone);
    void announce(const SharedFile &f);                         // fileHashed(), for every spelling asked for
    struct Root { QString path, real; };
    QList<Root> realRoots() const;
    QString sharedSpelling(const QString &path) const;
    void applyHashSettings();
    void onHashed(const HashResult &r);
    void queueChangedLater(const QString &path);   // [net-612]
    void indexEntryLocked(const Entry &e);
    void unindexLocked(const Entry &e);
    void scheduleUpdate(bool soon = false);
    void pushRemovalNow();   // [net-3] a file left the shares: every network hears it at once
    void emitProgress(const QString &current);
    void entriesChanged() { ++m_entriesGen; }   // [iss-64]
    void countShown() const;                     // [iss-64]
    int countedLocked(const QString &path) const;   // [iss-64] 0 not counted, 1 shared and not hashed, 2 shared and hashed
    void shownProgress(int *done, int *total, bool keep) const;   // [iss-64] hashed (never back) and shared, while it reads
    void updateWatcher(const QStringList &dirs);
    QString findPathLocked(const FileHashes &h, quint32 deny = 0) const;
    bool partialFound(const FileHashes &h, SharedFile *out, quint32 deny) const;   // [net-611] a running download
    // [net-611]
    void loadFolderNets();
    void saveFolderNet(const QString &folder);
    void restampAll();                                // every entry again after a change of the choices
    void stampLocked(Entry &e) const { e.file.netsOff = m_nets.offAt(e.file.path); }
    bool underEffectiveFolder(const QString &path) const;
    void dropUnheldRestrictions();                    // choices and exclusions no shared folder holds any more
    void forgetNetsAt(const QString &folder, bool notify);
    void forgetExcluded(const QStringList &paths, const char *why);   // D5: unshared entries that no longer restrict
    void keepExcluded(const QString &path);
    struct ForgetJob {
        QMutex m;
        QSet<QString> keep;   // unshared again while its entry was being forgotten
    };
    std::shared_ptr<ForgetJob> m_forget = std::make_shared<ForgetJob>();   // [net-611] shared with the scan's thread
    // [net-611] the drive of each shared folder (mx::storageRootOf: its place and what it is), noted at the first
    // complete scan that finds the folder there, in the session of that scan. Nothing below a shared folder is
    // removed while another drive is at its place, nor before its note is of an earlier session (unless the folder
    // is on the profile's drive)
    struct DriveNote {
        QString drive;
        int session = 0;
    };
    QHash<QString, DriveNote> m_drives;
    int m_session = 0;                 // counted up at each start
    QSet<QString> m_otherDriveSaid;    // logged once a session
    mx::FateProbe m_probe;
    bool m_probeSet = false;
    void loadDriveNotes();
    void dropUnheldDriveNotes();
    bool busyLocked(const QString &path) const;
    // [iss-47] offline; busy; [mine-614h] let go of by a download and not compared with the disk yet
    bool hiddenLocked(const Entry &e) const { return e.offline || busyLocked(e.file.path) || m_afterBusy.contains(e.file.path); }
    void setOfflineRoots(const QStringList &roots);   // [iss-47] B6
    void emitOfflineFiles();                          // [iss-47] B6 when they changed
    void lookForOfflineRoots();                       // [iss-47] B6

    Settings *m_settings;
    Database *m_db;
    LibraryDao *m_dao;

    QPointer<PublishView> m_publishView;   // [pubview]
    mutable QReadWriteLock m_lock;     // guards m_entries + m_index + partial provider
    QHash<QString, Entry> m_entries;   // path -> entry (shared or hashed-on-request)
    QMultiHash<QByteArray, QString> m_index;   // kind byte + hash -> every path with it ([net-611] two copies: both)
    PartialFinder m_partialFinder;
    PartialReader m_partialReader;
    PartialDetails m_partialDetails;   // [up-1]
    PartialLister m_partialLister;     // [share-ed2k] round 2
    QSet<QString> m_busy;              // [up-1] normalised paths written by running downloads
    QSet<QString> m_deleting;          // [del-611] those a delete is to take (setBusyPaths)
    // [mine-614b] busy paths a download let go of (not for a delete), until a scan that started after that lists what is
    // there again: a scan skipped them while they were busy, so they are in no list for a moment. Path -> when ([mine-614j]
    // monoMs(), a clock that never steps back); m_scanStartMs: when the scan that runs now started
    QHash<QString, qint64> m_released;
    // [mine-614h] entries under paths a download let go of (or a delete that did not happen): hidden (no list, no lookup
    // by hash, on any network) until their size and time are compared with the disk. The same: shown again as soon as
    // the look has answered (lookAfterBusy, off the main thread). Not the same (written, cut, grown): hidden until read
    // again (onHashed, with what is on the disk then, or a scan that finds them in the cache). Not there: hidden until
    // the scan drops them. [mine-614i] held: a download let go of it (not a delete): heldForDownload says so for as long
    // as the mark hides it, a torrent that shares it is not stopped for it
    struct AfterBusy {
        qint64 sinceMs = 0;
        bool held = false;
        // [mine-614k] readings refused since the release (a virus scanner, a backup, no read right for a moment): when
        // the first was (monoMs) and how many; read again with growing pauses, held until refusedHoldMs()
        qint64 refusedSinceMs = 0;
        int refused = 0;
    };
    void refusedLater(const QString &path, const AfterBusy &mark);   // [mine-614k]
    QHash<QString, AfterBusy> m_afterBusy;
    // [mine-614i] the looks: marked entries not asked for yet (main thread); one look per entry and release, on a
    // thread of its own (a drive that does not answer holds neither the window nor the quit: it is not waited for)
    QSet<QString> m_toLook;
    int m_looksRunning = 0;
    qint64 m_lookStartedMs = 0;
    bool m_lookRetry = false;
    struct LookState {   // [mine-614j] shared with the looks' threads: stop() and a look's post under one lock
        std::mutex mutex;
        std::atomic<bool> stop{false};
    };
    std::shared_ptr<LookState> m_look = std::make_shared<LookState>();
    std::function<void(const QString &)> m_lookHook;   // tests: called on the look's thread before a file is looked at
    struct LookResult {
        QString path;
        qint64 sinceMs = 0, size = 0, mtimeMs = 0;   // the mark and the entry it looked for
        int state = 0;                               // 0 the same, 1 changed, 2 not there
    };
    void lookAfterBusy();
    void tookLooks(const QList<LookResult> &results);
    QHash<QString, Entry>::iterator eraseEntryLocked(QHash<QString, Entry>::iterator it);   // [mine-614j] with its mark
    qint64 m_scanStartMs = 0;
    QHash<qint64, QList<FileIdentity>> m_held;   // [del-611] withheld files by their size (setHeldFiles)

    QList<SharedFolder> m_folders;     // user folders (main thread)
    QSet<QString> m_excluded;
    QSet<QString> m_scanExcluded;   // [netcol-604] m_excluded when the running scan began

    std::shared_ptr<HashGate> m_gate = std::make_shared<HashGate>();   // [hash-1] before the pools: their threads use it until they end
    QThreadPool m_scanPool;
    QThreadPool m_hashPool;            // the shares: background priority
    QThreadPool m_promptPool;          // [hash-1] requestHash(): somebody waits for these
    HashGate::Load m_load = HashGate::Load::None;
    QHash<QString, std::shared_ptr<HashGate::Job>> m_running;   // read right now
    QMultiHash<QString, QString> m_spellings;   // shared path -> other spellings whose hashes were asked for
    QSet<QString> m_again;             // changed on the disk while being read
    QHash<QString, int> m_changedTries;   // [net-612] read again later (queueChangedLater): the times it changed
    QSet<QString> m_busyStopped;       // [del-611] its read was stopped because it became busy (closed at once)
    QSet<QString> m_storedAside;       // in the hash cache, maybe not yet when the running scan read it
    int m_bulkRunning = 0, m_promptRunning = 0;
    QFutureWatcher<ScanResult *> m_scanWatcher;
    bool m_scanning = false;
    bool m_listedOnce = false;   // [del-611] scanListed() came in this run
    bool m_rescanPending = false;
    QStringList m_hashQueue;
    QStringList m_promptQueue;         // [hash-1] served first, by m_promptPool
    QSet<QString> m_queued;
    QSet<QString> m_priority;          // requested via requestHash (always hashed)
    int m_inFlight = 0;
    int m_hashTotal = 0;               // this round of reading (logs); [iss-64] the status counts the whole library:
    int m_hashDone = 0;
    // [iss-64] the shared files the first field counts ("N files shared", fileCount()) and how many of them are hashed,
    // kept without a pass over the list at each update of the status: counted again after a change of the entries
    // (entriesChanged()), and a finished reading (onHashed) counts its own file
    std::atomic<quint64> m_entriesGen{1};
    mutable quint64 m_countedGen = 0;
    mutable int m_countShared = 0, m_countHashed = 0;
    mutable int m_shownDone = 0, m_shownTotal = 0;   // what the status said last in this round of reading: never back
    QString m_current;
    std::atomic<bool> m_cancel{false};
    std::atomic<int> m_hashRuns{0};
    mutable std::atomic<qint64> m_listed{0};   // [iss-9] entriesListed()
    std::atomic<int> m_hashingNow{0}, m_hashPeak{0};   // [set-1]
    bool m_started = false;
    bool m_stopped = false;
    std::atomic<bool> m_lastComplete{false};
    std::atomic<bool> m_lastWalked{false};   // [audit-611]
    std::atomic<qint64> m_holdUntil{0};
    QStringList m_unknown;                    // (m_lock)
    QList<SharedFile> m_missing;              // (m_lock) missing below a shared folder, noted for 90 days
    void noteUnknown(const QStringList &unknown);
    QString m_lastGap;

    QTimer m_updateTimer;              // debounced filesChanged (500 ms)
    QTimer m_pushTimer;                // debounced sharedFilesUpdated (2 s)
    QTimer m_rescanTimer;              // periodic
    QTimer m_watchDebounce;
    QElapsedTimer m_scanClock;         // [hash-1] how long a scan takes
    QFileSystemWatcher *m_watcher = nullptr;
    QStringList m_offlineRoots;        // [iss-47] B6 shared folders that were not there at the last look
    FolderNets m_nets;                 // [net-611] main thread; entries carry what it says for them
    QHash<QString, QString> m_netIds;  // [net-611] folder with choices -> its identity (to find it after a move outside)
    QHash<QString, QJsonObject> m_netUnknown;   // [net-611] names of networks of a newer version, kept as they were
    QStringList m_offlineSent;         // what offlineFilesChanged() said last
    QTimer m_offlineTimer;             // looks for them now and then (on the scan's thread: a dead network drive can hang)
    bool m_offlineLooking = false;
    qint64 m_lastProgressMs = 0;
    bool m_suggestHome = true;
};

} // namespace mx

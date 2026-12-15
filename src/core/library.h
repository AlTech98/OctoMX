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
#include <QtCore/QPointer>
#include <QtCore/QReadWriteLock>
#include <QtCore/QSet>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>

#include <atomic>
#include <functional>

#include "mx/plugin.h"
#include "mx/services.h"

#include "mx/hash_gate.h"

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
    QList<QByteArray> aichPartHashes(const FileHashes &h) const;
    // [iss-9] The file files() lists under this path (the same spelling as QFileInfo::absoluteFilePath()),
    // hashed or not: one lookup instead of the whole list (the engine asks once per seeded file)
    bool sharedFileAt(const QString &path, SharedFile *out) const;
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
    void setBusyPaths(const QSet<QString> &paths);
    // [iss-47] B6 the files kept for shared folders that are offline (not there at the last look): not offered,
    // their hashes kept; offered again, without being read, when the folder is back
    QStringList offlineFiles() const;
    bool isBusy(const QString &path) const;
    // [hash-1] What the download engine is doing now: hashing the shares gives way to it
    void setEngineLoad(HashGate::Load load);
    std::shared_ptr<HashGate> hashGate() const override { return m_gate; }   // [lt-1]
    QStringList sharedFolderPaths() const override;                           // [share-gnut]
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
    void indexEntryLocked(const Entry &e);
    void unindexLocked(const Entry &e);
    void scheduleUpdate(bool soon = false);
    void pushRemovalNow();   // [net-3] a file left the shares: every network hears it at once
    void emitProgress(const QString &current);
    void updateWatcher(const QStringList &dirs);
    QString findPathLocked(const FileHashes &h) const;
    bool busyLocked(const QString &path) const;
    bool hiddenLocked(const Entry &e) const { return e.offline || busyLocked(e.file.path); }   // [iss-47]
    void setOfflineRoots(const QStringList &roots);   // [iss-47] B6
    void emitOfflineFiles();                          // [iss-47] B6 when they changed
    void lookForOfflineRoots();                       // [iss-47] B6

    Settings *m_settings;
    Database *m_db;
    LibraryDao *m_dao;

    QPointer<PublishView> m_publishView;   // [pubview]
    mutable QReadWriteLock m_lock;     // guards m_entries + m_index + partial provider
    QHash<QString, Entry> m_entries;   // path -> entry (shared or hashed-on-request)
    QHash<QByteArray, QString> m_index;// kind byte + hash -> path
    PartialFinder m_partialFinder;
    PartialReader m_partialReader;
    PartialDetails m_partialDetails;   // [up-1]
    PartialLister m_partialLister;     // [share-ed2k] round 2
    QSet<QString> m_busy;              // [up-1] normalised paths written by running downloads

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
    QSet<QString> m_storedAside;       // in the hash cache, maybe not yet when the running scan read it
    int m_bulkRunning = 0, m_promptRunning = 0;
    QFutureWatcher<ScanResult *> m_scanWatcher;
    bool m_scanning = false;
    bool m_rescanPending = false;
    QStringList m_hashQueue;
    QStringList m_promptQueue;         // [hash-1] served first, by m_promptPool
    QSet<QString> m_queued;
    QSet<QString> m_priority;          // requested via requestHash (always hashed)
    int m_inFlight = 0;
    int m_hashTotal = 0;
    int m_hashDone = 0;
    QString m_current;
    std::atomic<bool> m_cancel{false};
    std::atomic<int> m_hashRuns{0};
    mutable std::atomic<qint64> m_listed{0};   // [iss-9] entriesListed()
    std::atomic<int> m_hashingNow{0}, m_hashPeak{0};   // [set-1]
    bool m_started = false;
    bool m_stopped = false;

    QTimer m_updateTimer;              // debounced filesChanged (500 ms)
    QTimer m_pushTimer;                // debounced sharedFilesUpdated (2 s)
    QTimer m_rescanTimer;              // periodic
    QTimer m_watchDebounce;
    QElapsedTimer m_scanClock;         // [hash-1] how long a scan takes
    QFileSystemWatcher *m_watcher = nullptr;
    QStringList m_offlineRoots;        // [iss-47] B6 shared folders that were not there at the last look
    QStringList m_offlineSent;         // what offlineFilesChanged() said last
    QTimer m_offlineTimer;             // looks for them now and then (on the scan's thread: a dead network drive can hang)
    bool m_offlineLooking = false;
    qint64 m_lastProgressMs = 0;
    bool m_suggestHome = true;
};

} // namespace mx

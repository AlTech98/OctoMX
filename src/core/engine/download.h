// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine: one download (a file or a torrent bundle): identity, sources, the shared range
// scheduler, the store (PartStore or TorrentStore), its state machine and persistence.
#pragma once

#include <QtCore/QFileInfo>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QSet>

#include <functional>
#include <memory>
#include <vector>

#include "core/engine/disposer.h"   // [del-1] taken by [after-files]
#include "core/dao.h"
#include "core/diag/diag_rules.h"
#include "core/engine/disposer.h"
#include "core/engine/engine_types.h"
#include "core/engine/part_store.h"
#include "core/engine/torrent_store.h"
#include "core/engine/verify_job.h"
#include "core/engine/withheld_samples.h"   // [net-611]
#include "mx/i2p.h"
#include "mx/log_text.h"

namespace mx {
class Settings;
class Library;
class DownloadsDao;
class HashLinksDao;
}

namespace mx::engine {

// What a Download needs from the engine (implemented by DownloadEngine::Private).
class EngineHost {
public:
    virtual ~EngineHost() = default;
    virtual Settings *settings() const = 0;
    virtual DownloadsDao *dao() const = 0;
    virtual HashLinksDao *links() const = 0;
    virtual Library *library() const = 0;
    virtual TorrentBackend *backend() const = 0;
    virtual QList<NetworkPlugin *> plugins() const = 0;
    virtual bool pluginUsable(NetworkPlugin *p) const = 0;     // enabled + not Disabled
    virtual NetworkPlugin *pluginFor(Net n) const = 0;        // CanFetchRanges plugin of that net
    virtual QThreadPool *pool() const = 0;
    virtual const Tuning &tuning() const = 0;
    virtual QString incomingDir() const = 0;
    virtual QString incompleteDir() const = 0;
    virtual bool keptPart(const QString &path) const { Q_UNUSED(path) return false; }   // [slsk-1] of a removed download, kept
    // [slsk-1] another download of the list has it (a kept one taken up again under a new id keeps its file's name)
    virtual bool partInList(const QString &path, const class Download *except) const { Q_UNUSED(path) Q_UNUSED(except) return false; }
    virtual int openSourcesGlobal() const = 0;
    virtual qint64 bufferedGlobal() const = 0;
    virtual void changed(class Download *d, bool important) = 0;   // → transferChanged (throttled)
    virtual void finished(class Download *d) = 0;                  // completed: frees a queue slot
    virtual void completedFile(class Download *d) = 0;             // downloadCompleted
    virtual void notice(class Download *d, const QString &text) = 0;   // [ver-1] → downloadNotice
    virtual void sharingChanged() = 0;                             // [ver-1] busy paths / partial sharing: now
    // [iss-10] issue #41: one of these files is seeded as a torrent of the library now (bt/seedLibrary, or seeded
    // from Shared Files), not by a download
    virtual bool librarySeeds(const QStringList &paths) const { Q_UNUSED(paths) return false; }
    virtual bool i2pReady() const { return false; }   // [iss-10] I2P is ready: torrents over I2P are reachable
    // [iss-12] a rename ended (TransferService::downloadRenamed)
    virtual void renamed(class Download *d, bool ok, const QString &text) { Q_UNUSED(d) Q_UNUSED(ok) Q_UNUSED(text) }
    // [iss-12] where the markers of a running rename are kept (in the profile, never beside a user's files)
    virtual QString renameMarkerDir() const { return QString(); }
    // [iss-12] another download (or torrent of the session) uses this path: its file or folder, now or when done
    virtual bool pathUsedByOther(const class Download *self, const QString &absPath) const { Q_UNUSED(self) Q_UNUSED(absPath) return false; }
    // [iss-12] the names in a folder that torrents of either session have or will write, not self's (a completion
    // there takes the next free name)
    virtual QStringList torrentNamesIn(const class Download *self, const QString &dir) const { Q_UNUSED(self) Q_UNUSED(dir) return {}; }
    // [ed3k-1] start the download again from zero with another size (Download::noteSize); the host asks
    // Download::sizeSwitchRefused() again when it acts; `text` is the notice to the user
    virtual void restartWithSize(class Download *d, qint64 size, const Sentence &text) { Q_UNUSED(d) Q_UNUSED(size) Q_UNUSED(text) }
    // [del-1] files removed off the main thread, by the engine's disposer (disposer.h: one job after the other, the
    // deletes of removed downloads among them): job.paths deleted for good ([del-611] file by file, never a folder), then
    // the folders of job.pruneDirs that are empty then. `done` comes on the
    // main thread with what went (result.deleted, pruned) and what could not (result.failed with
    // result.errors); guard what it uses (the caller may be gone by then). This default runs it here (a host of a test)
    virtual void disposeFiles(const DisposeJob &job, std::function<void(const DisposeDone &)> done)
    {
        const DisposeDone d = runDispose(job);
        if (done) done(d);
    }
    // [net-611] files of this download that are never to be hashed, listed or offered (the engine's withheld files; a
    // download of its torrent does not take them over): the copies a cut move may have made (Download::takeCutMove)
    virtual void withholdFiles(class Download *d, const QStringList &paths) = 0;
    // [net-611] the files withheld for this download below `dir` are no longer (a cut move that waited for its drive is
    // settled now: what it made there is the torrent's again, or withheld anew)
    virtual void releaseWithheld(class Download *d, const QString &dir) = 0;
    // [ask-files] the user is to choose files of this download (TransferService::filesToChoose); it waits for that
    // (choosingFiles() 2) or `proposed` names what a request would add
    virtual void filesToChoose(class Download *d, const QList<int> &proposed) { Q_UNUSED(d) Q_UNUSED(proposed) }
    // [ask-612] files of the same names are in its folder and it waits for the user's answer (existingFilesFound)
    virtual void existingFiles(class Download *d) { Q_UNUSED(d) }
    // [ask-612] the files OctoMX made for this torrent in this folder, as it left them: path relative to the folder ('/')
    // -> its size and modification time then (stamped when the row completed or was removed with its files kept, and
    // for withheld files). A file there that is still exactly so is this download's own, not the user's: no question.
    // pending: a stamp is being taken (off the main thread): the look waits for it
    struct OwnClaim {
        qint64 size = -1;
        qint64 mtimeMs = 0;
    };
    virtual QHash<QString, OwnClaim> ownClaims(const QString &torrentId, const QString &save, bool *pending = nullptr) const
    {
        Q_UNUSED(torrentId) Q_UNUSED(save)
        if (pending) *pending = false;
        return {};
    }
};

class HostView;

class Download : public QObject {
    Q_OBJECT
public:
    Download(EngineHost *host, const DownloadRecord &rec, QObject *parent = nullptr);
    ~Download() override;

    // ---- identity / record
    QString id() const { return m_rec.id; }
    DownloadRecord &record() { return m_rec; }
    const DownloadRecord &record() const { return m_rec; }
    const FileHashes &hashes() const { return m_rec.hashes; }
    qint64 size() const { return m_rec.size; }
    bool isFinished() const;          // Completed (or Seeding)
    bool isPausedByUser() const { return m_userPaused; }
    bool hasError() const { return !m_rec.errorText.isEmpty() && m_errorState; }
    bool isActive() const { return m_active; }
    int sourceSlotCount() const { return int(m_slots.size()); }   // [iss-11] the memory line
    bool wantsToRun() const;          // not paused, not finished, not errored
    QString torrentId() const { return m_torrentId; }
    QString originalUri() const { return m_rec.uri; }
    QString partPath() const;

    void restoreState(const QByteArray &blob);
    void removeStaleParts() const;   // [slsk-1] at the start
    void removeStaleParts(const QFileInfoList &candidates) const;   // [freeze-611] of a listing made once
    QByteArray saveState() const;
    void persist(bool full);          // full = upsert record + blob; else progress + blob (deferred)

    // ---- [i2p-1] how it uses I2P. What "only over I2P" may touch is decided in one place: i2p_view.h
    I2pMode i2pMode() const;
    bool hidden() const;              // a torrent "only over I2P"
    bool canSetI2pMode() const;       // a torrent, also one that finished in an earlier session
    bool onlyAllowed() const;         // it never ran openly ([i2p-616] else "only" asks first: TransferInfo::i2pOnlyClosed)
    bool setI2pMode(I2pMode mode);    // false: not a torrent
    // a new download, before it is stored: the mode asked for, and whether it is a torrent (only a torrent is hidden)
    void initI2pMode(I2pMode mode, bool torrent);
    void followSession();             // the torrent session says "only": so does the download, before it does anything

    // ---- control (called by the engine)
    void activate();
    void deactivate();                // → Locally Queued (engine decides)
    void setUserPaused(bool paused);   // [iss-5] of a finished torrent: its seeding (setSharePaused)
    // [iss-5] Pause / Resume of a finished download that a network shares again by itself: a torrent that
    // seeds. The other networks offer finished files from the Library (Shared Files), not per download.
    // sharing(): TransferInfo::sharing (1 shared now, 0 paused by the user, -1 nothing to pause)
    bool canPauseSharing(QString *why) const;
    bool sharePaused() const { return m_sharePaused; }
    int sharing() const;
    bool seedLimitStopped() const;   // [iss-47] the seeding limit stopped it: Resume lets it seed again
    // [iss-10] issue #41: the networks that offer the file(s) of a finished download now (its Network column):
    // BitTorrent while its torrent seeds or the library seeds the file as a torrent; every other network that
    // serves files while it is on and connected, the file is in Shared Files and that network takes it (eD2k and
    // Kad: with its eD2k hash; the OctoMX network: not while it is only there over I2P). Empty: offered nowhere.
    QList<Net> offeredNetworks() const;
    // [iss-47] round 3: the row's Network column, its tool tip and the local API read one value: the one the engine's
    // check took last (offeredNow; refreshOffered takes it again, true when it changed). Each read asking the networks
    // anew let the API run up to a check ahead of the row
    QList<Net> offeredNow() const;
    bool refreshOffered();
    // [iss-47] the files of a torrent that finished in an earlier session (no store then): from the backend, kept
    // while the save folder and the renamed names stay the same (a rename, a move and the backend's new metadata
    // drop them at once). Empty while the backend does not know the torrent.
    QStringList finishedTorrentPaths() const;
    QStringList liveTorrentPaths() const;   // [load-604] offeredNetworks(): the running torrent's files
    void retry();
    void cancel(bool deleteData);
    // [ui-j] what the download has on disk (what deleting it would remove, what always stays)
    // pruneDirs: folders of a folder torrent to remove afterwards when they are then empty
    DownloadDiskInfo diskInfo(QStringList *pruneDirs = nullptr) const;
    // [del-1] the same without a look at the disk, for a delete that looks when the files are free (disposer.h)
    // [own2-612] forDelete: with what proves which files of its torrent it wrote (DiskPlan::unproven; asks the backend)
    DiskPlan diskPlan(bool forDelete = false) const;
    // why the kept files of a plan stay (diskInfo's keptWhy); [own2-612] kept: the files listDisk kept
    static QString keptWhy(const DiskPlan &plan, const QStringList &kept = {});
    // [ui-j] stop for removal: every source closed, pending writes of the part file written (keep)
    // or dropped (delete), the part file closed; a torrent leaves the backend (its files stay, its
    // resume data in the profile goes). Nothing is deleted here.
    // [seed-611] torrentStays: its torrent goes on in the backend without this row (TorrentBackend::keepWithoutRow):
    // the row lets go of it, the backend keeps it
    void stopForRemoval(bool keepData, bool torrentStays = false);
    // [api-2] removing a download that is finishing (a part file: the final check, then the move to
    // the target folder). FinalCheck: the check is cancelled (cancelFinalCheck), the download is
    // removed as a partial one (its data is the part file). Moving: the move is never cut; the removal
    // runs once its outcome is applied (removeAfterMove): moved = finished, else partial. RetryWait: the
    // move waits for a preview player to let go (the file is still the part file): stopFinishing()
    // and removed as a partial one. A torrent's completion (its files stay where they are): None.
    enum class Finishing { None, FinalCheck, Moving, RetryWait };
    Finishing finishing() const { return m_completing ? m_finishPhase : Finishing::None; }
    void cancelFinalCheck(int waitMs);   // the running check stops (waits at most waitMs for it), its result is dropped
    // [api-2] the removal runs once the move's outcome is applied. Its mode is stored with the
    // download's state at once (a quit before the move ends: the removal runs at the next start,
    // pendingRemoval()); the status text says that it was taken.
    void removeAfterMove(std::function<void()> then, FileRemoval mode, bool keepIfFinished);
    bool removalPending() const { return bool(m_afterMove); }
    // a removal registered in an earlier session (stored state): true with its mode
    bool pendingRemoval(FileRemoval *mode, bool *keepIfFinished) const;
    void clearPendingRemoval() { m_removeMode = -1; m_removeKeepIfFinished = false; }   // it is being done now
    static TypedText removalStatusText() { return MX_TT("Moving... (it is removed when the move ends)"); }
    void stopFinishing();                // RetryWait: the move is not tried again
    // [ui-j] a finished row that points to a file the download did not create (already in the library)
    void setNotOwned(bool on) { m_notOwned = on; }
    void setPriority(int p);
    void setWantedFiles(const QList<int> &idx);
    // ---- [bundle-1] a request for more of its torrent (Search: the whole torrent, Select Files, another file of it;
    // Transfers: Select Files). canWiden(): a torrent whose file list is known, not renamed, checked, promoted, moved
    // or removed right now. wantedNow(): the files it wants (every file of the torrent when it wants all).
    // missingFiles(want): what of `want` (empty = every file) it does not want yet (empty: nothing new).
    // widen(add, sources): it wants those files too. A download of one file of the torrent becomes the torrent's row
    // (its name and size; the sources of the other networks keep serving that file); a finished one downloads again
    // (what it has stays and is checked by the pieces); the backend is told the union. sources: the request's,
    // already mapped to the torrent's files (bundlePath)
    bool canWiden() const;
    QList<int> wantedNow() const;
    void wishGivenAgain(TorrentBackend *be, const QString &id);   // [part-612] a tick the session's torrent did not take
    QList<int> missingFiles(const QList<int> &want) const;
    bool widen(const QList<int> &add, const QList<SearchSource> &sources);
    // [bundle-1] a file of the torrent by its path inside it (as BundleFile::path); -1 = none
    int torrentFileIndex(const QString &bundlePath) const;
    // ---- [ask-files] the user chooses the files of a torrent of several files before any of its data
    // (download_choose.cpp; DownloadRequest::askFiles, TransferInfo::chooseFiles). askForFiles(): a new download
    // fetches only the torrent's file list (the backend wants no file of it, the other networks and the search by
    // name wait). At the list: one file downloads at once, several wait (choosingFiles() 2: no store data, no place
    // in the queue, the engine tells the window). takeChoice(): setWantedFiles while it waits (empty = every file).
    // holdForChoice(): a waiting download after a start: its torrent stays paused and wants nothing
    int choosingFiles() const { return m_askFiles == 3 ? 0 : m_askFiles; }
    bool holdsForChoice() const { return m_askFiles > 0; }   // nothing of its data is fetched (nothing to check either)
    void askForFiles();
    bool takeChoice(const QList<int> &idx);
    void holdForChoice();
    // ---- [ask-612] a new torrent meets files of the same names in its folder (download_exist.cpp; DownloadRequest::
    // ifExists). armExisting(): a new download; when it adds its torrent new, nothing of it is wanted and the names of its
    // files wait for the engine (TorrentBackend::setNamesGate) until lookExisting() has looked at its folder (off the main
    // thread): nothing in the way, or the answer is given by the policy, decides at once; else it waits (existWait() 2,
    // no place in the queue, the window is told) for answerExisting(). namesHeldFor(tid, fromUrl): the gate's answer.
    // mine: files of the torrent taken up as they are whatever the policy (Other Files Of This Torrent...: the ones the
    // library lists for it, shown there as here)
    void armExisting(int ifExists, const QList<int> &mine = {});
    int existWait() const { return m_existStage; }
    // [wine-612] the names of its torrent's files are not decided yet: it is new and has not added its torrent, or its
    // folder is still to be looked at (1) or the user's answer waits (2). Until then nothing of it is written, and what
    // an earlier row of its torrent left (EngineHost::ownClaims) still has to be told from the user's files
    // [mine-612] armed counts until the download has its torrent's store (startTorrent clears it then, a promotion too;
    // a record of a download promoted in 6.12 keeps the flag until it runs): a download that waits before its start
    // (paused, queued, restored) has its torrent's id from the request already, and is undecided all the same
    bool namesUndecided() const { return (m_existArmed && !m_torrent) || m_existStage == 1 || m_existStage == 2; }
    bool namesHeldFor(const QString &tid, const QString &fromUrl = QString()) const;
    bool answerExisting(int answer);   // int(IfExists): NewName or UseMine; false: it does not wait
    // [safe-1] the safe quit: beginShutdown() closes every source, gives the reservations back and
    // starts syncing the part file (no wait); shutdown(waitMs) waits up to waitMs until it is synced,
    // then stores the record (it claims only what is synced). true = nothing was left unsaved.
    void beginShutdown();
    bool shutdown(int waitMs);
    qint64 unsavedBytes() const;
    // [safe-1] "check before trusting": set at the start after an unclean stop (what the last session
    // wrote is unproven); stored, shown in the status text, cleared when a check ran: a torrent's
    // recheck through the backend, the whole-file check at completion (and Verify File, step D)
    bool checkFirst() const { return m_checkFirst; }
    void setCheckFirst(bool on);
    // [ui-k] called once when the download is restored: one that is finished now is not news in this
    // session (TransferInfo::finishedBefore), until it is downloaded again and finishes again
    void noteFinishedBefore()
    {
        m_finishedBefore = isFinished();
        m_completedBefore = m_rec.completed;
    }
    // [safe-1] step D: start that check (Verify File, without a notice of its own; the engine runs one or
    // two at a time). false = not started: later (busy now) or nothing to check (the flag is cleared and
    // the current rules apply: the whole-file check at completion)
    bool startCheckFirst();
    // [safe-1] a move to the target folder that a stop interrupted (PartStore's "<part>.moving"):
    // finished when the file arrived, else the completion runs again (called at start)
    void resolveInterruptedMove();
    void tick(qint64 now);            // 1 Hz housekeeping
    void addSources(const QList<SearchSource> &sources, NetworkPlugin *from, bool fromRequest);
    void mergeRequest(const DownloadRequest &req);
    void learnHashes(const FileHashes &more, bool trusted, const QString &why);
    void learnHashSet(const QString &kind, qint64 unit, const QList<QByteArray> &hashes);
    void hashLinksFound(const FileHashes &all, qint64 size);
    bool matchesLink(const FileHashes &known, qint64 size) const;
    void networkCameUp(NetworkPlugin *p);   // a plugin just connected: ask it now
    // [glue-2] per-transfer / per-source actions
    void findMoreSources();                 // ask every network again now (no state reset)
    void enterQueue();                      // reopen every known source now (back-off cleared)
    bool removeSource(const QString &key);  // drop a source for good (not re-added when found again)
    bool setSourcePriority(const QString &key, int priority);
    bool setTarget(const QString &dir, const QString &name);   // final location (part-file downloads)
    // Blob for restoreState(): `path` is an existing partial file whose first `held` bytes are data.
    static qint64 heldInState(const QByteArray &blob, QString *partPath);   // [slsk-1]
    static QByteArray stateForExistingFile(const QString &path, qint64 held);
    // [engine-4] per-download Auto Find Sources (minutes, 0 = never) / Auto Enter Queue (max remote
    // queue rank, 0 = never); -1 = global default. Persisted in the blob.
    void setAutoFindSources(int minutes);
    void setAutoEnterQueue(int n);
    int effectiveAfs() const;
    int effectiveAeq() const;
    // [engine-4] sources of the search hit the download was started from (and later updates of it)
    void addHitSources(const SearchHit &hit);
    // [engine-4] background size+name search on the keyword networks (candidates, verified before trust)
    bool wantsNameSearch(qint64 now) const;
    SearchQuery nameSearchQuery() const;
    void nameSearchStarted(qint64 now, const QList<Net> &nets);
    void nameSearchHits(const QList<SearchHit> &hits);
    void nameSearchFinished();
    QStringList takeFileListWants();        // [merge-1] bundle rows of the name search worth a file list
    // [engine-4] sources we exchange data / queue slots with right now (S= / secondary connections)
    int connectedSources() const;
    // [dl-1] download order (priorities, never conditions) and preview of the partial file
    void setOrder(bool sequential, bool firstLast, bool notify = true);   // notify = false: before transferAdded
    bool sequential() const { return m_seq; }
    bool firstLast() const { return m_firstLast; }
    PreviewInfo previewInfo() const;
    QString preparePreview(int fileIndex, QString *error);
    void dropPreview();               // remove the preview link / copy (best effort)
    static QString previewDirOf(const QString &incompleteDir);
    static void cleanPreviews(const QString &incompleteDir);   // [del-611] at the start: only what OctoMX made there

    // ---- torrent events (routed by the engine by id)
    void onTorrentMetadata();
    void onTorrentChanged();
    void onTorrentPieceFinished(int piece);
    void onTorrentPieceFailed(int piece);
    void onTorrentFinished();
    void onTorrentFlushed();   // [safe-1] the backend wrote what it had verified
    void onTorrentError(const QString &text);
    void onTorrentRemoved();
    void torrentReAdd();              // [ui-j] the removal of an earlier download of this torrent finished
    void onTorrentStorageMoved(const QString &path, bool ok, const QString &error);   // [engine-3]
    void takeCutMove();   // [net-611] a move a stop cut, as the backend settled it (TorrentSnapshot::cut*)
    QString movePlace() const;   // [net-611] where its files go while a move runs or a cut one waits (else empty)
    // [net-611] a move of its torrent's files runs (or a cut one is not taken up yet): a removal waits for its end
    // (afterTorrentMove: run once the move ended, failed, was given up, or its torrent left the session)
    bool torrentMoveRunning() const;
    void afterTorrentMove(std::function<void()> op) { m_afterTorrentMove.push_back(std::move(op)); }
    bool removalWaitsForMove() const { return !m_afterTorrentMove.empty(); }
    bool cutMoveWaiting() const { return m_cutWaiting; }   // [net-611] its drive is away: paused until a later start
    void onUrlTorrentAdded(const QString &url, const QString &id);
    void onUrlTorrentFailed(const QString &url, const QString &error);
    QString promoteTorrentId() const { return m_promoteTorrent; }
    bool waitsForUrl(const QString &url) const
    {
        return (!m_pendingTorrentUrl.isEmpty() && m_pendingTorrentUrl == url) || (!m_promoteUrl.isEmpty() && m_promoteUrl == url);
    }

    // ---- [ver-1] Verify File / Restart Download (TransferService::verifyDownload / restartDownload)
    bool canVerify(QString *why) const;
    bool startVerify();
    bool isVerifying() const { return m_verify.running; }
    // [iss-11] Verify File waits its turn: the engine runs a few checks at a time (one per disk) and
    // starts this one with startVerify() when one ends. Stored: a program closed before its turn
    // verifies it after the next start.
    bool requestVerify();
    bool verifyWanted() const { return m_verifyWanted; }
    bool awaitsBlockHashes() const { return m_repairWhole; }
    bool canRestart(QString *why) const;
    // the record and the engine-state blob the restarted download starts from: identity, place,
    // priority, wanted files, per-download options and the trusted block hashes; nothing of its data
    DownloadRecord restartRecord() const;
    // newSize: for a start with another size (noteSize): no block hashes; the link's size and hashes, the
    // other size tried and the link's size confirmed go with it
    QByteArray restartBlob(bool keepTorrent, bool newSize = false) const;
    // [ed3k-1] the size of the link (or record) the download was made with, for its whole life; the hashes
    // that came with it
    qint64 linkSize() const { return m_linkSize > 0 ? m_linkSize : m_rec.size; }
    FileHashes linkHashes() const { return m_linkHashes.isEmpty() ? m_rec.hashes : m_linkHashes; }
    // why the download may not start again with `size` now (empty: it may); asked by noteSize and again by
    // the host when it acts
    QString sizeSwitchRefused(qint64 size) const;
    bool sizeTried() const { return m_sizeTried; }
    bool linkSizeConfirmed() const { return m_linkConfirmed; }
    bool ownPart(const QString &path) const { return ownPartFile(path); }
    // stop everything for a restart: sources, checks, the part file (closed, pending writes dropped);
    // keepTorrent: the torrent stays in the backend, paused (its files are disposed of, then rechecked)
    void stopForRestart(bool keepTorrent);
    // a restarted torrent download waits until its old files are gone (persisted)
    void setRestartPending(bool on);
    bool restartPending() const { return m_restartPending; }
    // [del-611] what the restart says when its old data went (a size switch's sentence: shown, logged), kept with the
    // mark over a stop; empty: the restart's own account of what went
    void setRestartNote(const QString &shown, const QString &logged) { m_restartNote = {shown, logged}; }
    const QStringList &restartNote() const { return m_restartNote; }
    bool restartFrom610() const { return m_restartFrom610; }   // [del-611] its old data was promised the trash

    // ---- [trk-1] Edit Trackers: the user's change belongs to one torrent and is given to the backend
    // whenever that torrent is added
    QString trackerTorrent() const;             // whose trackers are edited (empty: not known yet)
    bool canEditTrackers(QString *why) const;
    bool editTrackers(const TrackerEdit &edit);
    TorrentTrackers plannedTrackers() const;    // of a torrent that is not in the backend yet

    // ---- [iss-12] Rename... (download_rename.cpp): the name shown and the name on the disk; what identifies
    // the download (hashes, sources, the torrent's info-hash) never changes. inner: a file or folder inside a
    // torrent of several files (a path as in TransferInfo::files), empty = the download itself. true = done
    // (a plain file) or started (a torrent: onTorrentRenamed() ends it); false = refused, *error says why
    bool canRename(QString *why) const;
    bool rename(const QString &newName, const QString &inner, QString *error);
    void onTorrentRenamed(bool ok, const QString &error);
    void resolveInterruptedRename();   // at the start: a rename of a finished file that a stop cut
    QString networkName() const { return m_origName.isEmpty() ? m_rec.name : m_origName; }   // the name the networks know
    // [iss-12] a rename of it runs: one the engine started, or the rest of one a stop cut that the backend finishes
    bool isRenaming() const;
    // [iss-12] a removal that waits for the rename: stored with the state at once (pendingRemoval(), done at the
    // next start after a quit, like a removal that waits for a move)
    void noteRemovalAfterRename(FileRemoval mode, bool keepIfFinished);
    // a path this download uses or will use in its folder (its file, its torrent's files and folders, the
    // name an unfinished download gets): `key` as mx::names::sameNameKey() of the clean absolute path
    bool usesPath(const QString &absPath, bool caseSensitive) const;
    // [iss-12] TorrentBackend::setKnownFiles: the file this row has or will have when it is not a torrent's (the
    // torrents count their own files): its path and *size (-2: not known yet), else empty; and whether the torrent
    // `id` is this row's (its own, the one it is promoted to, the one its file is part of)
    QString knownFile(qint64 *size) const;
    bool ownsTorrent(const QString &id) const;
    // [seed-611] the torrents it owns (ownsTorrent) and the ones it takes up again once it runs (a promotion or a fallback
    // of the last session); empty entries possible
    QStringList claimedTorrents() const
    {
        return {m_torrentId, m_promoteTorrent, m_fallbackTorrent, m_restorePromote,
                m_rec.hashes.btih.size() == 20 ? QString::fromLatin1(m_rec.hashes.btih.toHex()) : QString()};
    }
    void afterRename(std::function<void()> op) { m_afterRename.push_back(std::move(op)); }   // remove waits for it
    void syncTorrentNames();   // the names the backend has (a stop between its record and ours), and the record
    QString originalName() const;      // TransferInfo::originalName
    bool isOwnName(const QString &name, const QString &inner) const;   // [iss-12] the name it (or that file inside it) had before a rename

    // ---- library hand-over
    void onFileHashed(const SharedFile &f);
    bool awaitsHashOf(const QString &path) const { return m_awaitHashPaths.contains(path); }
    // [up-615] issue 65: the row's torrent is reported with its metadata (it joined the session, or its store was
    // attached): what onFileHashed kept for that moment is done now, and a record that never took in the library's hashes
    // of its finished file takes them from the file Shared Files has at its place
    void torrentBack();
    // [up-615] C1: a library file written later than this after the torrent completed it is not taken as the torrent's
    // (the last write of a torrent's file precedes its completion: measured in tst_engine_bt; the slack covers FAT's 2 s
    // steps and the clock of a network drive)
    static constexpr int kCompletedSlackSec = 60;
    static constexpr int kFailsNoVerdict = 3;   // [aich-616] r4 failures of a unit without a strike, at most

    // ---- reporting
    TransferInfo info() const;
    TransferInfo briefInfo() const;   // [engine-4] identity + state, no source rows
    void pieceMapOf(QByteArray *state, QByteArray *fill) const;   // [ui-i] TransferInfo::pieceMap / pieceFill
    int knownSources() const;
    int waitingUnverified() const;
    bool checkDeadEnd(qint64 now);    // hint-only / candidate sources we cannot verify yet
    int openSources() const;
    qint64 bufferedBytes() const;
    QVariantMap debugInfo() const;
    // [diag-1] counters for the Connection Test, and the sentence it derived (TransferInfo::diagnosis)
    diag::DownloadFacts diagFacts() const;
    bool setDiagnosis(const ShownText &text, int level);   // true = changed
    // partial sharing (thread-safe parts are inside PartStore)
    PartStore *partStore() const { return m_part.get(); }
    // [up-1] What others may be served of this running download: the identity, the byte ranges
    // verified against TRUSTED hashes (never against a provisional set), a reader limited to them,
    // and the trusted eD2k part set its parts are checked against (empty if none). ok = false when
    // nothing can be served (no verified bytes, a folder torrent, no metadata).
    struct ServeView {
        bool ok = false;
        FileHashes hashes;
        qint64 size = 0;
        QString name, path;
        RangeSet verified;
        QList<QByteArray> ed2kParts;
        std::function<QByteArray(qint64, qint64)> reader;
        int btFile = -1;   // a single-file torrent: its file's index
    };
    ServeView serveView() const;
    quint32 folderNetsOff() const;   // [net-611] the networks switched off for the folder it is saved into
    // [share-ed2k] round 2 a download restored paused or queued, a part file with verified data and nothing of a
    // torrent: its part file is opened now (as activate() would), so serveView() serves it. true: opened.
    bool openForServing();
    // [up-1] Files (or a torrent's folder) this unfinished download writes into: the library must
    // not hash or share them as complete files.
    QStringList busyPaths() const;
    // [hot-603b] the files of its torrent that are not complete by the torrent's own count (pieces checked, not the size
    // on the disk), whatever state the row is in: never hashed, listed or offered (a finished row: its unwanted files
    // that hold only the edges of shared pieces, or nothing). Without the torrent's state yet: the record's unwanted files
    QStringList incompleteTorrentFiles() const;
    // [net-611] of those whose torrent's state is known: the places of each (its path as in incompleteTorrentFiles()) the
    // torrent had and did not have, for the samples of a withheld file (withheld_samples.h)
    QHash<QString, engine::FileGaps> incompleteTorrentGaps() const;
    // [after-files] files of its torrent it does not want, that are not complete, that this download made (not on the
    // disk before it, not larger than the torrent's file, not a torrent seeded in place): the backend takes them off the
    // disk. Asked when the row completes and once a session for a finished row (a profile of 6.02 with such files).
    // complete: also unwanted files that are complete (Select Files, its tick box). true when it asked the backend
    bool dropUnwantedFiles(bool complete = false);
    void lookForUnwanted();   // [after2] once, when the backend says that the torrent is finished
    QList<int> unwantedFiles(bool complete) const;   // what dropUnwantedFiles() would name now
    // [after-files] why file `i` of the torrent stays (empty: it may go); the rules of docs/status/after-files.md
    QString whyLeftoverStays(const TorrentSnapshot &sn, int i, bool complete) const;
    void dropReleased(const TorrentSnapshot &sn);   // the backend closed them: the rules again, then the disposer
    void askDropComplete(const QHash<int, QPair<qint64, qint64>> &shown);
    QHash<int, QPair<qint64, qint64>> unwantedFileStamps() const;   // [after2] size and time of its unwanted files now   // now when finished, else when it completes (this session)
    // [hash-1] what it does to the disk right now: a whole file or torrent is read for its check / data arrives
    bool checksDisk() const;
    bool receivesData() const { return m_active && !isFinished() && m_rateEma >= 16 * 1024; }

    // ---- [str-1] streaming (download_stream.cpp): a player reads the file through the local API.
    // A stream download fetches only the bytes ahead of the open read positions (restrict = it was
    // created for the stream: nothing else of the file is fetched, it is never stored in the
    // database and never completes into the incoming folder); a stream that joined a normal
    // download only moves those bytes to the front (restrict = false).
    struct StreamRead {
        qint64 pos = 0;          // store coordinates: the next byte the player wants
        qint64 urgentEnd = 0;    // [pos, urgentEnd): needed now (deadlines, first in the order)
        qint64 end = 0;          // [urgentEnd, end): the buffer ahead (read-ahead)
        bool   waiting = false;  // the player waits for pos right now
    };
    void setStream(bool on, bool restrict, int fileIndex, const QString &partPath = QString());
    bool streaming() const { return m_streamOn; }
    bool streamRestricts() const { return m_streamOn && m_streamRestrict; }
    int streamFile() const { return m_streamFile; }
    void setStreamReads(const QList<StreamRead> &reads);
    // The streamed file in store coordinates (empty while the size or the file list is not known)
    Range streamSpan() const;
    // What a player can be given from `pos` (store coordinates) on: the contiguous bytes that are on
    // disk and right (verified; or received, where the only check is a large unit, see
    // streamTrustsReceived()), the file they are in and its offset in store coordinates.
    struct StreamServe {
        QString path;            // the file on disk
        qint64  fileBase = 0;    // store offset of byte 0 of that file
        qint64  avail = 0;       // bytes servable at pos
        bool    unverified = false;
    };
    StreamServe streamServable(qint64 pos) const;
    RangeSet streamServableSet() const;   // everything servable now (store coordinates)
    bool streamTrustsReceived() const;
    // The stream ends: keep = it becomes a normal download (fetches the rest, completes into `dir`)
    void endStream(bool keep, const QString &dir);
    void markKeptCache();   // [del-611] the folder of a stream kept as a download: no stream cache any more
    void setStreamNote(const TypedText &text) { m_streamNote = text; }
    // no player for a while: every source is let go (a torrent pauses); a player that comes back
    // opens them again
    void setStreamIdle(bool idle);
    bool streamIdle() const { return m_streamIdle; }
    qint64 streamDiskBytes() const;       // what its cache holds on disk now
    QString streamFileName() const;       // the streamed file's name (empty while a bundle's file list is not known)
    // the torrent backend says: the bytes of this verified piece are in its file now
    void streamPieceOnDisk(int piece);

signals:
    void needsSchedule();

private:
    // [net-611] a cut move's copy, read beside the file it was copied from before it may go (runCutProof)
    struct CutProofAsk {
        QString copy, from;
        engine::FileStamp stamp;
    };
    void runCutProof(const QList<CutProofAsk> &asks, std::function<void(const QList<CutProofAsk> &, const QStringList &)> then);
    void moveEnded();   // [net-611] runs what waits for the end of the move (afterTorrentMove), on the next turn
    void endCutWait(const QString &to);   // [net-611] a cut move that waited for its drive is settled
    std::vector<std::function<void()>> m_afterTorrentMove;
    bool m_cutWaiting = false;
    bool m_cutWaitUserPaused = false;   // [net-611] the user paused it (before or during the wait): it stays paused after it
    // [net-612] the program had paused it with this reason when the wait began (setError(..., true)): paused again for it
    // after the wait, unless the user paused or resumed it meanwhile; empty: not paused by the program
    ShownText m_cutWaitPausedFor;
    QString m_cutWaitTo;   // [net-611] where the move that waits went (kept as "movingTo" for the next start)
    bool m_testMoveReported = false;   // [net-611] the seam MX_ENGINE_TEST_CUT_TAKE_AFTER_REPORT
    std::shared_ptr<std::atomic_bool> m_cutProofStop = std::make_shared<std::atomic_bool>(false);
    QStringList unshareHidden();      // [i2p-1] ([i2p-616] the exclusions it made)
    // [str-1]
    RangeSet streamTarget(const RangeSet &target) const;
    DownloadsDao *recordDao() const;      // the database, or none for a stream (never stored)
    bool streamStart(SourceSlot *s, const RangeSet &cand, qint64 *pos);
    void applyStreamToTorrent();
    void dropStaleStreamRequests();
    void streamPieceDone(int piece);
    bool streamPieceGot(qint64 piece) const;        // verified by the torrent backend
    bool streamPieceReadable(qint64 piece) const;   // ... and its bytes are in the file
    bool streamWholeFileReadable() const;
    void askStreamPiecesOnDisk();
    bool m_streamOn = false, m_streamRestrict = true;
    bool m_streamIdle = false;
    int m_streamFile = -1;
    QList<StreamRead> m_streamReads;           // aligned to the check units where only checked bytes are served
    QList<StreamRead> m_streamGiven;           // as the stream service gave them
    RangeSet m_streamWant;                    // union of [pos, end) of every read
    RangeSet m_streamUrgentWaiting;           // [pos, urgentEnd) of the reads whose player waits: endgame only there
    TypedText m_streamNote;                    // "Streaming: ..." text the stream service sets
    QBitArray m_streamGot;                    // torrent pieces finished (events, fresher than the snapshot)
    // A finished piece is not at once in its file (the backend verifies it in memory and writes it
    // later): a player gets the pieces the backend confirmed in the file (confirmPiecesOnDisk)
    QBitArray m_streamHave;
    QHash<int, qint64> m_streamAsked;         // piece -> when the backend was asked for that
    bool m_streamTrustHave = false;           // the backend cannot tell: a finished piece is taken as written
    QList<QPair<int, int>> m_streamSent;      // the piece deadlines the backend has now
    qint64 m_streamSentMs = 0;
    QString m_streamSentFor;                  // the torrent they were sent for
    // stores
    void ensureStore();
    void createPartStore();
    void resetBrokenStore();
    bool startTorrent(QString *error);
    void attachStore(Store *s);
    Store *store() const;
    bool isTorrent() const { return m_torrent != nullptr; }
    // sources
    SourceSlot *slotFor(const QString &key) const;
    void openMoreSources();
    void openSlot(SourceSlot *s);
    void closeSlot(SourceSlot *s, bool failed, const TypedText &why, const QString &code = QString());   // code: banned / dropped by default
    void closeAllSources(const QString &code = QStringLiteral("dropped"));   // [up-1] code: RangeSource::setCloseReason
    void connectSource(SourceSlot *s);
    void onSourceState(SourceSlot *s);
    // [ed3k-1] a source of the ed3k plugin said what size it has the file at (descriptor().extra "fileSize")
    void noteSize(SourceSlot *s, qint64 size);
    void sizeTrialOver();
    bool sizeProven() const { return m_sizeProven; }
    // another size than the link's, not proven yet: only ed3k sources, which pass on checked blocks only, are used
    bool sizeOnTrial() const { return m_rec.size != linkSize() && !m_sizeProven; }
    void onSourceData(SourceSlot *s, qint64 off, const QByteArray &bytes);
    void onSourceFinished(SourceSlot *s, qint64 off, qint64 len, bool ok, const QString &err);
    void strike(SourceSlot *s, const TypedText &why);
    bool blackBoxRecords(qint64 s, qint64 e, const QList<SourceSlot *> &contributors) const;
    void ban(SourceSlot *s, const TypedText &why);
    void cancelSlotRequests(SourceSlot *s, const QString &why);
    void mapSourcesToFiles();
    bool mapSlot(SourceSlot *s);
    bool slotUsable(const SourceSlot *s) const;
    bool slotReady(const SourceSlot *s) const;
    RangeSet slotAvailability(const SourceSlot *s) const;
    // scheduling
    void schedule();
    bool pickChunk(SourceSlot *s, const RangeSet &freeSet, const RangeSet &inflight, bool endgame, Request *out);
    void issue(SourceSlot *s, const Request &r);
    void checkTimeouts(qint64 now);
    void replaceSlowSources(qint64 now);
    void cancelRedundant();
    // verification results
    void onUnitVerified(qint64 s, qint64 e);
    void onUnitFailed(qint64 s, qint64 e);
    void onUnitAbandoned(qint64 s, qint64 e);
    void onStoreError(const QString &text, bool diskFull);
    void applyHashSets();
    // [engine-3] per-source hash sets (RangeSource::hashSetReceived) + corruption black box
    void onSourceHashSet(SourceSlot *s, const QString &kind, qint64 unit, const QList<QByteArray> &hashes);
    bool adoptEd2kSet(const QList<QByteArray> &data, const QString &providerKey, bool trusted);
    void dropProvisionalSet(const QString &why);
    void banKey(const QString &key, const QString &why);
    // [aich-616] AICH recovery of failed eD2k parts (download.cpp, startAichRecovery)
    bool aichRecoverable(qint64 s, qint64 e) const;
    void startAichRecovery(qint64 s, qint64 e);
    void askAichRecovery(qint64 s);
    void onAichRecoveryData(SourceSlot *src, qint64 part, const QList<QByteArray> &entries);
    void checkAichBlocks(qint64 s);
    void finishAichCheck(qint64 s, qint64 e, const RangeSet &good, const QList<Range> &badList, int blocks);
    void endAichRecovery(qint64 s, const QString &why);
    void aichTick(qint64 now);
    void resumeAichRecoveries();
    void refineBlackBox(qint64 s, qint64 e);
    void syncAichRoot();                       // [aich-616] r2
    void switchAichOff(const QString &why);
    // [aich-616] r3 a unit that failed again after kept blocks: what the senders of the two attempts tell
    enum class AichAfterKept { Off, Again, OneSender };
    AichAfterKept judgeAichRefetch(qint64 s, qint64 e, const RangeSet &kept, const QHash<QString, RangeSet> &wrote, QString *sender) const;
    void forgetAichUnit(qint64 s);   // [aich-616] the black box of a part judged block by block
    void recordBlackBox(qint64 s, qint64 e, const QList<SourceSlot *> &contributors);
    void checkBlackBox(qint64 s, const QSet<QString> &struck);
    // discovery
    void findSources(bool force);
    void stopFindSources();
    void lookupHashLinks();
    // completion
    void maybeComplete();
    void finalizePart();
    void finishPart(const FileHashes &all, const QList<QByteArray> &ed2kParts, const QList<QByteArray> &aichParts, bool haveAll);
    // [safe-1] the file is in place at `path` (synced): the download is complete
    void completeAt(const QString &path, const FileHashes &all, const QList<QByteArray> &ed2kParts, const QList<QByteArray> &aichParts,
                    bool haveAll);
    void completeTorrentSynced();      // [safe-1] completeTorrent() after the files were synced
    void wholeFileFailed(const QStringList &mismatch);
    // [ver-1] Verify File
    struct VerifyRun {
        bool running = false;
        bool finishedFile = false;     // a finished download's file (its record stays finished until damage is found)
        bool torrent = false;          // the backend's recheck
        bool whole = false;            // only checksums of the whole file
        bool resumeAfter = false;      // it was running: goes on by itself afterwards
        bool stopped = false;          // Pause during the check
        qint64 total = 0, done = 0;    // bytes to check / checked
        int badUnits = 0;
        qint64 badBytes = 0;
        int partialUnits = 0;          // held in part only: not checkable
        RangeSet bad, good;            // a finished file: what the check found
        QString unitWord;              // "part" / "block" / "piece"
        QBitArray haveBefore;          // torrent: the pieces before the recheck
        int checksBefore = 0;
        qint64 startedMs = 0;
        bool readded = false;          // [iss-5] the torrent had left the session: taken back paused for the check
    };
    void beginPartCheck();
    void beginFileCheck();
    QList<VerifyJob::Block> verifyBlocks(QString *unitWord) const;
    void onVerifyBlock(qint64 s, qint64 e, bool ok, bool readable);
    void onVerifyWhole(const VerifyJob::Whole &w);
    void onVerifyFinished(bool stopped);
    void endVerify(const QString &text, const QString &status);
    void endVerify(const QString &text, const TypedText &status);   // [plural-1] a counted status
    void stopVerify();
    bool startTorrentVerify();
    // [iss-5] a finished torrent no longer in the BitTorrent session (the seed limit removed it, ...): its file
    // is checked with the checksums of the whole file, or the torrent is taken back paused from its .torrent
    bool wholeFileCheckable() const;
    QString keptTorrentFile() const;
    bool startReaddedVerify();
    void dropReadded();
    void pollTorrentVerify();
    void finishTorrentVerify(bool stopped);
    void enterRepair(const RangeSet &bad, const RangeSet &good, bool paused, bool awaitSets);
    void giveUpRepair(const QString &why);
    TypedText verifyStatusText() const;
    void setVerifyNote(const TypedText &text, bool sticky);
    void keepBlockHashes(qint64 tthUnit, const QList<QByteArray> &tthLevel, const QList<QByteArray> &ed2kParts, const FileHashes &file);
    void completeTorrent();
    void publishLinks(const FileHashes &all);
    // promotion part → torrent
    void considerPromotion();
    bool canFallBackToPart() const;
    void fallBackToPart();
    void tryPromote();
    // [iss-47] round 3: a torrent's metadata came after the file was finished: one piece checked against the file
    void checkTorrentAgainstFile(const TorrentSnapshot &sn, int idx, const std::function<void(const QString &)> &reject);
    // status
    void updateStatus();
    void setState(TransferState st, const TypedText &text);   // [lang-1] review 3: typed
    void setError(const TypedText &text, bool pauseIt);
    void markDirty(bool important = false);
    void setSharePaused(bool paused);   // [iss-5]
    void syncSharePause();              // [iss-5] the backend follows the user's choice (a restart without resume data ...)
    bool m_sharePaused = false;         // [iss-5] the user paused the seeding of this finished torrent (persisted)
    mutable QList<Net> m_offered;       // [iss-47] round 3: offeredNow()
    mutable bool m_offeredKnown = false;

    std::unique_ptr<HostView> m_view;   // [i2p-1] before everything that uses it
    EngineHost *m_host;                 // the view
    DownloadRecord m_rec;
    FileHashes m_hinted;                       // unconfirmed hash-link hints (not trusted)
    // [core-5] a TTH tree that arrived for a hinted (not trusted) TTH root: kept until the root is
    // trusted, never used to judge data before that
    qint64 m_hintTthUnit = 0;
    QList<QByteArray> m_hintTthLeaves;
    void checkClaimsAgainst(const FileHashes &verified);
    QList<FileHashes> m_rejected;              // hints / candidates proven wrong
    QList<QByteArray> m_ed2kParts;             // validated part hashes
    bool m_ed2kProvisional = false;            // [engine-3] m_ed2kParts reduce to no trusted ed2k hash (yet)
    QByteArray m_provisionalRoot;              // the ed2k root the provisional set reduces to
    int m_provisionalFailures = 0;             // [up-1] units that failed against the provisional set
    bool m_provisionalCorroborated = false;    // [up-1] a unit with data of OTHER sources than its sender matched it
    QList<qint64> m_deferredBlackBox;          // [up-1] units verified only by the set's sender's data: judged once corroborated
    QSet<QString> m_badSetFrom;                // [up-1] source keys whose hash sets proved wrong (persisted with the slots' strikes)
    void rejectHashSetOf(const QString &key, const QString &why);
    QString m_ed2kSetProvider;                 // source key that sent m_ed2kParts ("" = plugin-level / restored)
    struct BlackBoxEntry { QString key; QList<Range> ranges; QList<QByteArray> sha1; bool perBlock = false; };   // [aich-616] perBlock
    QHash<qint64, QList<BlackBoxEntry>> m_blackBox;   // failed unit start → what each contributor had sent
    // [aich-616] AICH recovery: per failed part (unit start) while it runs, its unit frozen in the store
    struct AichRecovery {
        PartStore *store = nullptr;   // the store the unit is frozen in
        QByteArray root;              // the trusted root it runs under
        QString askedKey;             // the source asked now ("" none)
        qint64 askedAtMs = 0;
        qint64 waitSinceMs = 0;       // since then no source could be asked (0: not waiting)
        QSet<QString> asked;          // sources asked for this part
        bool hashing = false;         // its blocks are being read
        bool resumed = false;         // [aich-616] r2 restored after a restart (no source has said anything yet)
    };
    QHash<qint64, AichRecovery> m_aichRec;
    QHash<qint64, QList<QByteArray>> m_aichProven;   // unit start → its block hashes the trusted root proved
    QByteArray m_aichProvenRoot;                     // the root they were proven under
    QHash<qint64, RangeSet> m_aichReclaimed;         // [aich-616] r2 units holding bytes kept on the root's word (r3: those bytes)
    QList<QPair<qint64, RangeSet>> m_aichKeptRestore; // [aich-616] r3 restored marks, kept once the store shows it holds them
    QHash<qint64, QHash<QString, RangeSet>> m_aichWrote;   // [aich-616] r3 unit → who wrote the bytes its last recovery looked at
    QHash<qint64, QList<Range>> m_aichBadBlocks;     // [aich-616] r3 unit → the blocks its last recovery found bad
    QHash<qint64, QSet<QString>> m_aichAvoid;        // [aich-616] r3 unit → sources it is fetched from only when no other can
    QHash<qint64, int> m_aichAgain;                  // [aich-616] r3 unit → recoveries again without a verdict (at most one)
    QSet<QString> m_aichSaidBy;                      // [aich-616] r2 sources that said the trusted root (this session)
    QByteArray m_aichStateRoot;                      // [aich-616] r2 the root m_aichBadFrom, m_aichOff and m_aichSaidBy hold for
    QSet<QString> m_aichBadFrom;                     // sources whose recovery data the root did not prove (persisted)
    QList<qint64> m_aichResume;                      // restored: parts that waited for recovery data at the last stop
    bool m_aichOff = false;                          // the root and the part hashes disagreed: no recovery any more
    int m_aichRecoveries = 0;                        // this session (debugInfo)
    qint64 m_aichKeptBytes = 0, m_aichRefetchBytes = 0;
    QHash<QString, qint64> m_aichCorruptBytes;   // [aich-616] per source: bad bytes proven block by block (eMule's count)
    QString m_movingTo;                        // [engine-3] torrent move_storage in progress
    QString m_cutMoveTo;                       // [del-611] one that a stop cut (startTorrent() takes up how it ended)
    QString m_moveError;                       // last failed move (debugInfo / status)
    int m_unitFailures = 0;                    // this session (debugInfo)
    qint64 m_failedUnitBytes = 0;              // bytes of failed units = what had to be fetched again
    qint64 m_tthUnit = 0;
    QList<QByteArray> m_tthLeaves;             // validated TTH level
    std::unique_ptr<PartStore> m_part;
    // [ver-1]
    VerifyRun m_verify;
    std::unique_ptr<VerifyJob> m_verifyJob;
    TypedText m_verifyNote;                     // the outcome of the last check, for the status text
    qint64 m_verifyNoteUntilMs = 0;            // ... of a running download: shown this long
    QString m_repairPath;                      // a finished file being repaired in place (persisted)
    bool m_damaged = false;                    // finished, known damaged, could not be repaired (persisted): not shared
    bool m_finishedBefore = false;             // [ui-k] finished in an earlier session ...
    QDateTime m_completedBefore;               // ... at this time
    bool m_noChecksum = false;                 // completed without any checksum known before (persisted)
    bool m_repairWhole = false;                // ... the repair of damage only the whole-file checksum shows (persisted)
    qint64 m_awaitSetsUntil = 0;               // ... it waits for block hashes from the networks until then
    bool m_restartPending = false;             // restarted torrent: its old files go first (persisted)
    QStringList m_restartNote;                 // [del-611] setRestartNote()
    bool m_restartFrom610 = false;             // [del-611] written by 6.10 (the trash was promised): its old files stay
    // [ed3k-1] Protocol.md 12.3, a size not proven: the link's size and hashes (persisted while another size
    // is tried); every ed3k source's size (source key -> size, this run); the other size was tried (never
    // again; persisted); a source had the link's size (never another size; persisted); a switch is on its way;
    // the time for the other size to be proven is over
    qint64 m_linkSize = 0;
    FileHashes m_linkHashes;
    QHash<QString, qint64> m_sizeVotes;
    bool m_sizeTried = false, m_linkConfirmed = false, m_sizeSwitching = false, m_trialOver = false;
    qint64 m_trialAt = 0;   // [ed3k-12] when the size on trial was started (ms since 1970, saved): a restart does not extend it
    // [ed3k-avail] the authors' finding 1 on 6.02 (12.3): time of the trial in which its sources only kept us queued (no
    // source held a slot) does not count (saved; ms). trialLeft(): what is left of the trial now
    qint64 m_trialQueuedMs = 0, m_trialTickMs = 0;
    qint64 trialLeft() const;
    // [ed3k-1] the ed3k plugin checked the final block under the root with the size in use (12.3): descriptor()
    // extra "sizeProven" of an ed3k source (persisted)
    bool m_sizeProven = false;
    std::unique_ptr<TorrentStore> m_torrent;
    QString m_torrentId;
    QString m_pendingTorrentUrl;
    QString m_partPath;
    QString m_fallbackTorrent;                 // part file running beside a torrent that had no metadata
    bool m_metaStalled = false;
    int m_askFiles = 0;                        // [ask-files] 1 the list is fetched, 2 it waits, 3 every file was chosen
                                               // before the list (given at the list); persisted
    qint64 m_askListSinceMs = 0;               // [ask-files] since when it asks for the list (this session)
    void fileListArrived(int realFiles);       // [ask-files] onTorrentMetadata
    bool askHolds() const { return m_askFiles > 0 || m_existStage == 1 || m_existStage == 2; }   // [ask-files] nothing but the torrent's file list is fetched
                                                                             // ([ask-612] or the names of its files wait)
    // [ask-612] download_exist.cpp
    int m_ifExists = 0;                        // int(IfExists) of its request; persisted
    bool m_existArmed = false;                 // a new download: its torrent's names wait for the look when it is added new
    int m_existStage = 0;                      // 1 held until the look, 2 waits for the answer; persisted
    bool m_existLooking = false;               // a look runs (this session)
    bool m_existTold = false;                  // the window was told in this session
    quint32 m_existSeq = 0;                    // the look whose answer counts
    QStringList m_existRel;                    // while 2: the wanted files in the way (relative to the save folder, '/')
    int m_existSame = 0;                       // of them with the torrent's size
    QString m_existSave;                       // the save folder looked at
    void lookExisting(int answer = -2);        // answer: the user's (then decided after the look), -2: the policy
    void existLooked(quint32 seq, int answer, const QVariantMap &found);
    QMap<int, QString> m_existGiven;           // stage 3: the names given (a restart before the session had them gives them again)
    qint64 m_existQuietSinceMs = 0;            // since when the session does not hold its names (this session)
    QList<int> m_existMine;                    // armExisting(mine); persisted
    bool m_existWantGiven = false;             // its wanted files were given in this session (giveExistWanted, existRelease)
    void giveExistWanted();
    void endExisting(const QMap<int, QString> &names, bool useMine, const QVariantMap &found);
    void existRelease();
    void existTick(qint64 now);
    TorrentSnapshot existSnap() const;
    bool existPad(int i, const QString &rel) const;
    QVariantMap existState() const;
    void restoreExist(const QVariantMap &m);
    bool m_deadEnd = false;                    // gave up: every source banned / dead
    bool m_deadEndBanned = false;              // [set-1] ... every source sent the wrong file (no auto-retry)
    QString m_torrentUrlHint;                  // extra["torrentUrl"] of a BitTorrent source
    bool m_triedTorrentUrl = false;                        // persisted once the part file exists
    QStringList m_trackers;                    // from BitTorrent sources' magnets
    TrackerEdit m_trackerEdit;                 // [trk-1]
    QString m_trackerTorrent;                  // ... of this torrent (empty: the one the download gets)
    bool m_trackerPending = false;             // ... not given to the backend yet
    void giveTrackerEdit(const QString &torrentId);
    QVariantMap trackerEditState(bool pending) const;
    std::vector<std::unique_ptr<SourceSlot>> m_slots;
    QHash<QString, SourceSlot *> m_byKey;
    QHash<QString, int> m_strikes;             // persisted per source key
    QSet<QString> m_banned;
    RangeSet m_restoreHeld, m_restoreVerified;  // from the blob until the part store exists
    bool m_active = false;
    bool m_userPaused = false;
    bool m_errorState = false;
    bool m_completing = false;
    Finishing m_finishPhase = Finishing::None;   // [api-2] see finishing()
    bool m_removing = false;                  // [api-2] removed while finishing: a late result of the check / the retry timer does nothing
    std::function<void()> m_afterMove;        // [api-2] a removal that waits for the move's outcome
    int m_removeMode = -1;                    // [api-2] its FileRemoval (-1 = none), stored with the state
    bool m_removeKeepIfFinished = false;
    std::function<void()> m_afterFlush;   // [safe-1] the rest of the completion, once the backend wrote everything
    // [flush-1] the wait for that answer: asked again now and then, never announced before it (see completeTorrent)
    int m_flushAsks = 0;
    qint64 m_flushSinceMs = 0;
    const char *checkFirstWhy() const;   // [small-611] the words of the check's log lines
    bool m_flushChecked = false;   // no answer came, its files were checked again: the next wait may end without one
    void waitFlush();
    bool m_quitting = false;                  // [safe-1] beginShutdown() ran
    bool m_checkFirst = false;                // [safe-1] see checkFirst()
    bool m_checkFirstRun = false;             // [safe-1] the check running now is the one after an unclean stop
    bool m_verifyWanted = false;              // [iss-11] Verify File asked for, waiting for its turn (stored)
    // [safe-1] bytes held from before an unclean stop that no check proved yet (in units not complete
    // then): a unit with them that fails its check is the disk's fault, nobody is blamed (persisted)
    RangeSet m_suspect;
    qint64 m_checkFirstSinceMs = 0;
    bool m_singleSource = false;               // whole-file failure policy
    // [slsk-1] one copy: a file no network knows a hash of (Soulseek). Nothing can prove that two users
    // hold the same file, so all its bytes come from one of them (m_copyKey)
    bool oneCopy() const;
    bool spareSource(const SourceSlot *s) const;
    bool copyUsable(const SourceSlot *s, qint64 now) const;
    bool chooseCopy(QList<SourceSlot *> &ready);   // false: the held part was dropped, schedule again
    // Which copy the held bytes are from (user and remote path; no user: another network). Stored in the same
    // blob as the held ranges, set and checked in one place, where bytes enter the store (copyAccepts). A copy
    // that is given up takes its part file with it: the next one gets a file of another name, so no older
    // record (a crash, a power cut) can ever continue it with the bytes of another copy.
    bool copyHeld() const;
    bool copyAccepts(const SourceSlot *s);
    bool hasNoChecksum() const;
    void dropCopy();
    bool needsNewPart() const;
    void newPart();
    bool dropMixed();
    QString freshPartPath() const;
    bool ownPartFile(const QString &path) const;
    QString m_copyKey, m_copyPath;
    bool m_copyLatin1 = false;
    bool m_partFresh = true;                   // the name of the part file never held a byte
    bool m_partNoSum = false;                  // it got bytes while no hash was known
    bool m_copyMixed = false;                  // held from more than one copy (while a hash could tell)
    qint64 m_copyDataMs = 0;                   // when it last sent something (or the download was activated)
    int m_wholeFileFailures = 0;
    qint64 m_awaitHashSetUntil = 0;             // whole-file failure: wait for a hash set first
    bool m_promoting = false;
    // [bundle-1] files of its torrent that were complete when it was widened: they stay shared (not busy) while the
    // rest downloads (stored)
    QList<int> m_widenKept;
    // [hot-603b] incompleteTorrentFiles() of the last state it was computed for (a torrent of 10,000 files is not walked
    // every second)
    mutable size_t m_incompleteKey = 0;
    bool m_dropComplete = false;   // [after-files] the complete unwanted files go too when it completes
    int m_dropLate = 0;            // [after2] tests (EngineTuning::dropLateLooks)
    bool m_dropLooked = false;   // [after-files] this session looked for unwanted files of a finished row
    // [after-files] the unwanted files of its torrent as OctoMX last saw them written (path in the torrent -> size and
    // time), taken when libtorrent closed them for a delete; a later start deletes only a file that is still so
    struct Leftover { qint64 size = -1; qint64 mtimeMs = 0; };
    QHash<QString, Leftover> m_leftovers;
    // [after2] the files this download ever gave libtorrent a priority above 0 for (only those can hold its data); stored
    // with the row; a row of an older version has no such note (m_everKnown false): none of its files goes
    bool m_everKnown = true;
    bool m_everAll = false;
    QSet<int> m_everWanted;
    void noteEverWanted(const QList<int> &wish);   // a wish given to libtorrent ({} = every file, {-1} = none)
    QHash<int, QPair<qint64, qint64>> m_dropShown;   // [after2] the tick box: size and time of each file as the window showed it
    bool m_dropFresh = false;          // this session saw it complete (or the user asked): a released file is taken as it is
    bool m_dropWithComplete = false;   // the drop asked includes complete files (the user ticked it)
    qint64 m_dropAskedMs = 0;          // a drop asked of the backend and not handled yet (0: none)
    // [frag-611] unticked files of a torrent that still downloads go at once (the backend takes their pieces out while it
    // runs): asked at m_dropRunAt (2 s after the last change of the wish, at most once in 30 s); each answer of the
    // backend (TorrentSnapshot::dropSerial) is handled once
    qint64 m_dropRunAt = 0, m_dropRunLast = 0;
    qint64 m_dropSerialSeen = 0;
    void dropAsked(TorrentBackend *be, const QList<int> &files);   // [drop-616] the ask, noted before it goes
    QList<int> runningDropFiles(const TorrentSnapshot &sn);
    QStringList m_disposing;           // given to the disposer: busy for the library until it is done
    mutable QStringList m_incomplete;
    QString m_promoteTorrent;                  // candidate torrent id while promotion is checked
    int m_promoteFile = -1;
    bool m_promoteTrusted = false;
    QSet<QString> m_awaitHashPaths;            // completed files handed to the library hasher ([iss-47] persisted)
    int m_hashWaits = 0;                       // [iss-47] hashes that waited for the backend to report the torrent
    QHash<QString, SharedFile> m_hashedLater;  // [up-615] hashed while the torrent was not reported: one per awaited path
    QSet<QString> m_hashNotTaken;              // [up-615] C1: library files not taken as the torrent's (said once)
    bool m_removed = false;                    // [up-615] stopForRemoval ran: its record is deleted, persist() writes nothing
    bool m_backRunning = false;                // [up-615] C2: torrentBack works through its files in slices
    int m_unfinishedWaits = 0;                 // [up-615] looks again while the torrent is not complete in the session
    bool m_unfinishedArmed = false;
    bool m_unfinishedSaid = false;
    void lookAgainSoon();
    // [up-615] C2: the torrent's files by their place, made once for a run of hashed files
    struct HashedFiles {
        TorrentSnapshot sn;
        QHash<QString, int> at;   // absolute path -> index in sn.files
        int real = 0;             // files that are not pad files
    };
    bool hashedFilesNow(HashedFiles *t) const;   // false: the torrent is not reported with its metadata
    int torrentFileProof(const SharedFile &f, const HashedFiles &t, const QString &path, int *index, const char **why) const;
    bool takeHashed(const SharedFile &f, const HashedFiles &t);   // true: something to save
    void takeHashedFrom(std::shared_ptr<const HashedFiles> t, QList<SharedFile> todo, int from, bool changed);
    qint64 m_lastFindMs = 0;
    QByteArray m_lastFindKey;
    int m_findRound = 0;
    qint64 m_lastPersistMs = 0;
    qint64 m_activatedMs = 0;
    qint64 m_lastDataMs = 0;
    qint64 m_lastScheduleMs = 0;
    bool m_dirtyBlob = false;
    bool m_seenSourceSinceActivation = false;
    double m_rateEma = 0;
    ShownText m_diagnosis;        // [diag-1]; [plural-1] typed
    int m_diagnosisLevel = 0;
    qint64 m_lastRateSampleMs = 0;
    QHash<int, qint64> m_verifiedByNet;        // verified bytes per mx::Net (foreign + part)
    qint64 m_btBytesAtStart = -1;
    QSet<QString> m_publishedLinks;
    bool m_schedPending = false;
    qint64 m_errorAtMs = 0;
    int m_retryAttempts = 0;
    // failed units with several contributors are re-fetched from ONE source ("isolated"), so a
    // second failure names the culprit; innocent contributors get their strike back on success
    QSet<qint64> m_isolated;                   // unit starts
    QHash<qint64, SourceSlot *> m_unitOwner;   // isolated unit → the source allowed to fill it
    QHash<qint64, QSet<QString>> m_failedBy;   // unit start → keys that wrote a failed copy of it (who re-fetches it)
    QHash<qint64, QSet<QString>> m_struck;     // [aich-616] r4 unit start → keys struck for it (forgiven if innocent)
    QHash<qint64, int> m_failsNoVerdict;       // [aich-616] r4 unit start → failures since it last verified
    QHash<QString, int> m_srcPriority;         // [glue-2] persisted per source key
    QSet<QString> m_userRemoved;               // [glue-2] persisted: cancelSource()
    // [engine-4]
    void sourceRows(QList<TransferSource> &out, QSet<int> &nets, int *active, qint64 now) const;
    void torrentRows(QList<TransferSource> &out, QSet<int> &nets, int *active) const;
    void discoveryRows(QList<TransferSource> &out) const;
    TypedText sourceStatus(const SourceSlot *s, qint64 now, int *rank) const;
    TypedText discoveryText(qint64 now) const;
    bool provisionalUsable(const SourceSlot *s) const;
    void considerProvisional(qint64 now);
    void enforceQueueLimit(SourceSlot *s);
    void creditWholeFile();
    SourceSlot *slotByAddress(const SearchSource &src) const;
    QHash<QString, SourceSlot *> m_byAddr;     // "<net family>|ip:port" → slot (one peer = one row)
    int m_afs = -1, m_aeq = -1;                // per-download overrides (-1 = global)
    bool m_queueOverride = false;              // "Enter Queue" pressed: stay in every remote queue (session)
    bool m_provisional = false;                // candidates used without a fine hash set (whole-file check decides)
    FileHashes m_provisionalClaim;             // the claim the provisionally used candidates share
    int m_nextOrder = 0;
    QHash<int, int> m_foundByNet;              // new sources per mx::Net this session
    QHash<int, int> m_reportedByNet;           // search-hit counts of networks that gave no address (Kad, eD2k servers)
    QSet<int> m_askedNets;                     // networks asked with findSources()
    int m_nameSearches = 0;                    // background size+name searches this session
    qint64 m_nextNameSearchMs = 0;
    bool m_nameSearchRunning = false;
    QList<Net> m_nameSearchNets;
    int m_nameCandidates = 0;                  // candidate sources the name searches found
    qint64 m_lastAskMs = 0;                    // last findSources round (for "next search in")
    qint64 m_lastTrustedDataMs = 0;
    TypedText fetchingFromIndexText() const;
    static TypedText summaryPeerStatus(const QList<TransferSource> &rest);
    // [lang-1] review 3: the head, then " (<index> reported 3 seeds, 5 peers)" and ", 4 trackers report no seeds"
    TypedText withSourceNotes(const TypedText &head, bool withTrackers) const;
    void logShares() const;                 // " (LimeTorrents reported 6 seeds, 4 peers)"
    int m_indexSeeds = -1, m_indexPeers = -1;  // swarm numbers a torrent index reported
    QString m_indexName;
    qint64 m_lastReannounceMs = 0;            // data from a trusted source (provisional mode decision)
    // [dl-1]
    bool m_seq = false, m_firstLast = false;
    // [ui-j] which torrent files were on the disk before this download (never deleted with it) and
    // whether it created the top folder of a folder torrent; known once the file list was known
    bool m_ownKnown = false;
    QStringList m_preexisting;                // torrent file paths (TorrentFile::path) that existed before
    bool m_topExisted = false;
    QStringList m_made;   // [own2-612] torrent files it put there itself (TorrentFile::path): its part file a promotion moved
    bool m_notOwned = false;                  // finished row of a file that was already in the library
    void noteOwnership(const TorrentSnapshot &sn);
    bool foreignDataStops();   // [i2p-1]
    bool m_orderBackendOk = false;            // the torrent backend follows the flags
    QString m_previewPath;                    // link / copy handed to a player (part files)
    int m_moveRetries = 0;                    // completion waits for a preview player to let go (Windows)
    QList<Range> orderFiles() const;          // wanted file spans (store coordinates), file order
    bool orderedStart(SourceSlot *s, const RangeSet &cand, const QList<RangeSet> &peerAvail, qint64 *pos);
    void applyTorrentOrder();
    QList<Net> orderFollowers() const;
    PreviewFile previewOf(int fileIndex, QString *path) const;
    // [merge-1] sources matched only by name and size: one judge, confirm or drop per network, waste cap
    struct CandNet {
        int     failed = 0;        // different sources of it that failed the check
        bool    confirmed = false; // a verified unit came from it
        bool    dropped = false;   // "the eD2k copy is a different file"
        qint64  fetched = 0;       // bytes fetched from it before it was confirmed / dropped
        QString why;
    };
    QHash<int, CandNet> m_candNets;           // by netFamily(), persisted
    FileHashes m_confirmedClaims;             // hash kinds learned only from confirmed candidates
    QHash<QString, int> m_confirmedFrom;      // kind ("ed2k", "sha1" ...) → netFamily it came from
    QString m_completionNote;                 // a hash disagreement found at completion, in plain words
    QList<QByteArray> m_btCandidates;         // further torrents that may hold this file (tried in turn)
    // [eng-1] which torrent is tried first, and what happens to one that gives no file list: the
    // search's swarm figure ranks them; a fetch without metadata for transfers/metadataTimeoutSec is
    // set aside (back-off 2, 5, 10, 20, 30 min) while another candidate is tried; the row says it all
    QHash<QByteArray, int> m_btSwarm;         // seeds + peers an index reported (-1 = unknown), persisted
    QHash<QByteArray, QString> m_btNames;     // torrent (folder) name for the row, persisted
    QHash<QByteArray, qint64> m_btRetryAt;    // set aside until (this session)
    QHash<QByteArray, int> m_btTries;         // fetches that gave no file list (this session)
    qint64 m_promoteSinceMs = 0;              // the current metadata fetch started (or was adopted)
    qint64 m_promoteAnnounceMs = 0;           // last re-announce of it
    int m_promotePeersMax = 0;                // most peers it had connected
    TypedText m_btNote;                        // the last thing that happened to a torrent, for the row
    TypedText m_btNoteShort;                   // [lang-1] the same without "tried again in ...", one whole text of ours
    QString m_restorePromote;                 // promotion torrent of the last session (adopted on restore)
    bool m_restorePromoteTrusted = false;
    void addBtCandidate(const QByteArray &btih);
    int btRank(const QByteArray &btih, qint64 now) const;
    bool btCandidateReady(qint64 now, QByteArray *best = nullptr) const;
    void setAsideTorrent(qint64 now, const QString &why);
    void watchPromotion(qint64 now);
    qint64 promoteLimitMs(qint64 now) const;  // how long the current fetch gets before the next candidate
    QString btLabel(const QByteArray &btih) const;
    bool btCandidateKnown() const;
    TypedText btPartStatus(qint64 now) const;   // the BitTorrent row while the part file runs
    TypedText btSwarmStatus() const;           // the BitTorrent summary row of a torrent download
    QByteArray m_promoteBlocked;              // a torrent promotion cannot take (exists already / cannot be added)
    QHash<QByteArray, QString> m_btTorrentUrls;   // .torrent URLs of candidate torrents (Internet Archive & co.)
    QString m_promoteUrl;                     // .torrent of a candidate torrent being fetched for promotion
    QByteArray m_promoteExpect;               // its info-hash
    FileHashes m_candidateHints;              // hint kinds that came from copies matched by name and size
    bool m_stalledSwap = false;               // the torrent gave no file list: the other copy's hashes judge
    void candidateFailed(SourceSlot *c, const TypedText &why);
    void candidateConfirmed(SourceSlot *c);
    void dropNetwork(int fam, const QString &why);
    bool candidateCapped(const SourceSlot *s, RangeSet *allowed) const;
    QString judgeText() const;
    QString disagreementNote(const QStringList &kinds) const;
    void forgetKinds(const QStringList &kinds);
    void nextTorrentCandidate();
    // [merge-1] the background search per file (the file, or each large file of a bundle)
    struct NameSubject {
        int     file = -1;         // torrent file index (-1 = the download itself)
        QString name;
        QString path;              // path inside the bundle
        qint64  size = 0;
    };
    QList<NameSubject> nameSubjects() const;
    NameSubject m_curSubject;
    int m_subjectTurn = 0;
    struct NameNetStat {
        int copies = 0;            // hits with the same size and name (all rounds)
        int sources = 0;           // sources they named
        int otherSize = 0;         // same name, another size (not the same file)
        int rounds = 0;            // rounds this network was searched in
        QString skipped;           // why it was not searched in the last round
    };
    QHash<int, NameNetStat> m_nameStats;      // by Net
    QStringList m_wantFileLists;
    qint64 m_lastNameSearchMs = 0;
    TypedText nameSearchNote(int net, qint64 now) const;
    bool lacksSources(qint64 now) const;
    // [iss-12] Rename... (download_rename.cpp)
    QString m_origName;                        // the name before the first rename (empty: never renamed), persisted
    QMap<int, QString> m_fileNames;            // a torrent's renamed files (index -> path, '/'), persisted: given to
                                               // the backend whenever the torrent is added again
    mutable QStringList m_offerPaths;          // [iss-47] finishedTorrentPaths(): what it found
    mutable QString m_livePathsKey;            // [load-604] liveTorrentPaths()
    mutable QStringList m_livePaths;
    mutable QString m_offerKey;                // [iss-47] ... and for what (empty: to be read)
    bool m_renaming = false;                   // a torrent rename runs (the backend answers)
    QString m_renameOld;                       // the name the item had when it began
    QString renameMarkerPath() const;          // <incomplete>/<id>.renaming: from and to of a plain file's rename
    void finishFileRename(const QString &from, const QString &to);
    bool renameTorrentFiles(const QString &newName, const QString &inner, QString *error);
    QMap<int, QString> m_renameFrom;           // the running torrent rename: index -> path before it ('/')
    QString m_renameFromAbs, m_renameToAbs;    // ... and what it renames on the disk (a file or a folder)
    void adoptTorrentNames(bool ok);           // after a torrent rename: record, ownership, library
    bool readTorrentNames(const TorrentSnapshot &sn);   // names and the original name from a snapshot
    void giveTorrentNames(const QString &id);  // before the torrent is added again
    void keepNameInTorrent(int fileIndex);     // a renamed download promoted to a torrent: the file gets its name
    QString m_keepName;                        // ... the name it gets (tried again while the check holds the file)
    int m_keepNameIdx = -1, m_keepNameTries = 0;
    void keepNameLater(const QString &why);
    bool m_addingTorrent = false;              // [iss-12] startTorrent() adds its torrent now
    bool m_renameIsKeep = false;               // the running torrent rename is keepNameInTorrent's, not the user's
    std::vector<std::function<void()>> m_afterRename;
    void runAfterRename();
    // [hash-614] our own readers of the files (the library's hashing, the ed3k and BitTorrent reads of the shares) let go
    // of what a rename moves: on Windows a file that is read cannot be renamed, nor a folder above it
    bool letReadersGo(const QStringList &paths, std::function<void()> go);
    void endReadHold() { m_readHold.reset(); }
    std::shared_ptr<struct ReadHold> m_readHold;   // the hold on the paths (HashGate::hold) until the rename has ended
    bool m_renameWaiting = false;                  // ... and the rename waits for the readers to close them
    QString renameFileNow(const QString &from, const QString &to, bool *ok);   // a finished file: marker, rename, record
    bool takenByOther(const QString &absPath) const;   // pathUsedByOther for a new path and its folders
    // [iss-12] a file of this torrent that a file of another torrent of the session has too (two torrents would
    // write one file): its path, else empty (the backend gives such a file a free name before it writes; a move
    // meanwhile would take the other's file along)
    QString torrentClash() const;
    void saveRenameState(QVariantMap &m) const;
    void restoreRenameState(const QVariantMap &m);
};

} // namespace mx::engine

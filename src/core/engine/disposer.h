// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine [del-1]: the files of a deleted download go on a thread of their own.
//
// A delete is decided on the main thread (Download::diskPlan(): what the download is, without a look at the disk) and
// done here once its files are free: what is on the disk is looked at then (listDisk(), the rules of
// Download::diskInfo()), not at the click, so a file libtorrent made after the click (its last writes when the torrent
// stops) goes too. The deletes and the folders left empty go on the same thread, one delete after the other in the
// order they were asked for; the outcome comes back on the main thread. [del-611] Every delete is for good, file by file
// (each only as it was looked at), then the download's own folders that are empty; nothing goes to the trash.
#pragma once

#include "mx/file_identity.h"
#include "mx/file_fate.h"   // [del-611]
#include <QtCore/QHash>
#include <QtCore/QStringList>
#include <QtCore/QThreadPool>
#include <QtCore/QVariantMap>

#include <atomic>
#include <functional>

#include "mx/trash.h"
#include "mx/types.h"

class QObject;

namespace mx::engine {

// What deleting a download's data needs, taken without touching the disk.
struct DiskPlan {
    enum class Kind { None, Torrent, Finished, Partial };
    Kind kind = Kind::None;
    bool finished = false;
    qint64 total = 0;
    // Torrent
    QString save;                  // the folder its files are in
    QStringList files;             // relative paths with '/' between folders (pad files left out)
    QList<qint64> done;            // per file: the bytes it received
    QStringList preexisting;       // relative paths ('/') that were on the disk before the download: they stay
    bool ownKnown = false;         // the download knows which files it made (false: every file stays)
    bool topExisted = false;       // the torrent's top folder was there before the download
    QString parts;                 // libtorrent's .parts file (empty: none)
    // [own2-612] files (relative, as `files`) of which this download can show no byte it wrote (never wanted; or wanted and
    // nothing written by the backend's count): each stays unless the look proves it its own. rel -> {"origin": the
    // identity noted when libtorrent had made it (mx::FileIdentity::toVariant): the file there is that one; "after": true,
    // wanted and not begun when the plan was taken: libtorrent may make it until the torrent has left the session, a file
    // born after `takenMs` (ms since the epoch) is its; "empty": true, a file of 0 bytes in the torrent: an empty one;
    // "zeros": the torrent's size of a file it wanted: one of exactly that size that holds only zeros (libtorrent makes a
    // file at its full size before it writes, sparse: nothing in it anybody could lose; read off the window thread
    // only), or one of 0 bytes (made and not sized yet: Windows)}
    QVariantMap unproven;
    qint64 takenMs = 0;
    // Finished (its one file) and Partial (its part file)
    QString path;
    bool adopted = false;          // Finished: the file was in the library before the download
    qint64 size = 0;               // Finished: its size (0: not known)
    qint64 held = 0, recDone = 0;  // Partial: bytes in the file, bytes the record counts
    bool ownPart = true;           // Partial: false for a file resumed in place
    // what the delete may remove: the library leaves it alone until the delete is done
    QStringList busy;

    QVariantMap toVariant() const;
    static DiskPlan fromVariant(const QVariantMap &m);
};

// [del2] What a file was when a delete listed it: the delete (also its retry, also at the next start) takes it only when
// it is still exactly that.
struct FileStamp {
    qint64 size = -1;
    qint64 mtimeMs = 0;
    bool link = false;     // a symbolic link at the file's path (the link goes, never its target)
    QString target;        // link: where it points
    // [del-611] which file it is (volume, file ID or inode, birth time; a plain file only), compared once more on the
    // handle or right before the delete (trash::Expect)
    mx::FileIdentity id;
    bool fresh = false;    // taken in this session (not read back from pending-deletes.json)
    // the same size, time and kind; and the same file where its identity was noted (the birth time is compared by
    // trash::removeFile, not here: wine changes it with every write)
    bool operator==(const FileStamp &o) const
    {
        return size == o.size && mtimeMs == o.mtimeMs && link == o.link && target == o.target
               && id.known == o.id.known && (!id.known || (id.volume == o.id.volume && id.id == o.id.id));
    }
    // [del-611] its identity tells this file from any other one, also over a restart: a birth time on Linux and macOS (an
    // inode number is used again; ext4, btrfs, XFS, APFS give one), the file ID on Windows. Without it a file is deleted
    // only on a stamp of this session (the same inode, size and time)
    bool proves() const
    {
#ifdef Q_OS_WIN
        return id.known;
#else
        return id.known && id.birth != 0;
#endif
    }
};
using Stamps = QHash<QString, FileStamp>;
FileStamp stampOf(const QString &path);
QVariantMap stampsToVariant(const Stamps &s);
Stamps stampsFromVariant(const QVariantMap &m);

// [del2] what else a delete must respect, decided on the main thread
struct ListLimits {
    QStringList claims;      // paths (files or folders) other downloads claim: never taken, and not ours in a folder
    bool readContent = false;   // [own2-612] Full: not on the window thread, a file may be read (DiskPlan::unproven "zeros")
    qint64 notAfterMs = 0;   // > 0: only files last modified at or before this (ms since the epoch); links stay
    const std::atomic<bool> *stop = nullptr;   // [own2-612] Dispose: ends a read for a proof (runDispose's closing)
    // [own2-612] > 0: "born after the plan" (DiskPlan::unproven "after") proves a file only when born at or before this:
    // the last moment the torrent could make it (it was seen to have left the session; the 10 s fallback's look; the end
    // of the last session for a delete taken up again: pending-deletes.json's "at")
    qint64 bornByMs = 0;
    bool noBirthProof = false;   // [own2-612] the clock went back since the delete was asked: no birth time proves a file
};
// [del2] the time a delete gives libtorrent's last writes and the file system's time steps (FAT: 2 s) after the moment
// after which nothing of the download can have been written (the torrent left the session, the record was written)
constexpr qint64 kWriteAllowanceMs = 5000;

// [del2] a relative path of a plan: not empty, not absolute (no leading slash, drive letter or UNC), no "", "." or ".."
// part with either slash
bool safeRelative(const QString &rel);
// [del2] empty when every path of the plan is safe; else why the whole plan is refused (nothing is deleted)
QString planProblem(const DiskPlan &plan);
// [del-611] what became of a path in a record that has no drive noted (6.10 wrote none; mx::fileFate() answers Away for
// such a record): Deleted only where it is certain, everything else Away. Deleted: its folder is there (and can be
// looked into); or the nearest folder above it that is there is not empty, can be looked into, is on the drive of
// `home` (the profile's folder: the system's drive where the user did not choose another) and is not a place drives
// are mounted at (/media, /media/<user>, /mnt, /run/media/<user>, /Volumes). A folder link on the way whose target is not
// there: Away. Same when it is there. Any thread (a drive that is away may make it slow).
// `restricts`: the record keeps files from being offered (withheld files, a delete that hides its paths): its folder
// being there counts only on the drive of `home` too (on Windows another stick can get the same letter and hold a
// folder of the same name: the record would end, and the first stick's incomplete file be offered when it is back)
mx::FileFate fateWithoutNote(const QString &path, const QString &home, bool restricts);
// [del2] the same key for the same path (cleaned, '/', case folded on Windows)
QString pathKey(const QString &path);

// What is on the disk by a plan: the files the download made (paths; [del-611] never a folder), the files that stay (kept) and, in pruneDirs, the folders of the torrent to remove afterwards when
// they are then empty (longest first). Any thread. [del2] Nothing when planProblem(); never a file below a symbolic link
// or junction between the save folder and it, never a folder at a file's path, nothing `limits` excludes; stamps (may
// be null) gets what each path was (every file inside a folder that goes as one).
enum class ListMode {
    Full,       // everything (di.bytes: what the files take on the disk)
    KeptOnly,   // only what stays (kept, keptWhy, inPlaceFile): a look at those files and nothing else
    Dispose     // paths and pruneDirs for the delete itself
};
DownloadDiskInfo listDisk(const DiskPlan &plan, QStringList *pruneDirs = nullptr, ListMode mode = ListMode::Full,
                          const ListLimits &limits = {}, Stamps *stamps = nullptr);
// [own2-612] the backend's word as the torrent left the session (TorrentBackend::leftWord: per file of the torrent the
// bytes written, the origins noted) applied to plan.unproven: a file it wanted at the click and wrote into since is the
// download's (it goes as one written before the click goes); of the others "born after the plan" proves nothing any
// more (a file libtorrent makes it writes into, or it is empty or holds only zeros: those proofs stay), and an origin
// noted since is taken. A file whose index is not noted (a plan of before): as before. Gives how many it proved written;
// -1: the word is of another folder than the plan's (savePath, compared as pathKey): not applied, the plan stays as it is
int applyLeftWord(DiskPlan &plan, const QList<qint64> &written, const QMap<int, QVariantMap> &origins, const QString &savePath);

// [after2] A file of a torrent that may go only by what it holds: every byte outside `parts` is zero, every part (a
// piece the torrent has) is on the disk as the torrent verified it (sha1 of a whole piece, or the expected bytes of a
// piece across the file's edge), at least one part verified, not larger than maxSize, the same file (device, inode,
// size, times) as when libtorrent closed it, at least 2 s before, and not open in another program (Linux: a lease). An
// empty file (emptyOk, maxSize > 0): it goes when it is still empty. Read and deleted through one descriptor below a
// folder descriptor walked down from the save folder without following a link (openat / unlinkat). Anything not known,
// a read error, a short read or a stop: it stays. Not on Windows yet: there every such file stays
struct ContentPart {
    qint64 offset = 0, length = 0;
    QByteArray sha1;               // 20 bytes: the piece's v1 hash
    QByteArray bytes;              // or the expected bytes
    bool written = false;          // [frag-611] blocks libtorrent wrote of a piece it does not have: not read; they count
                                   // only for a file whose origin is known and still the same (else: not known, it stays)
};
struct ContentRule {
    qint64 maxSize = -1;
    QList<ContentPart> parts;
    bool emptyOk = false;          // a file of 0 bytes goes (the conditions on it are the caller's)
    // the file when libtorrent closed it (takeIdentity)
    bool identity = false;
    quint64 dev = 0, ino = 0;
    qint64 size = -1, mtimeNs = 0, ctimeNs = 0, takenMs = 0;
    // [frag-611] the identity the file had when libtorrent had made it (none: an older row, a file on the disk before);
    // origin.changed: the change time of libtorrent's last write that the worker noted (0: none noted)
    mx::FileIdentity origin;
    // [frag-611] set by deleteByContent on the open file, not by the caller: 1 its change time is
    // origin.changed (nobody wrote since libtorrent), 2 another one (also an earlier one: a clock that was set back),
    // 0 not known. Blocks libtorrent wrote count only with 1
    int changeSince = 0;   // [frag-611] 3: the file system keeps no real change time (mx::FileIdentity::ctimeTrusted)
};
bool takeIdentity(const QString &path, ContentRule *rule);
// what the content check found (tests and the log)
enum class ContentVerdict { Deleted, Kept };
ContentVerdict deleteByContent(const QString &save, const QString &path, const ContentRule &rule, const std::atomic<bool> *stop, QString *why);
bool contentFits(const std::function<bool(qint64, char *, qint64)> &read, qint64 size, const ContentRule &rule,
                 const std::atomic<bool> *stop, QString *why);   // the rule through a reader (Windows)
extern std::function<void(const QString &path)> g_contentReadHook;   // tests: after the first block of a file is read
// [own3-613] tests: the withheld files a look at the records of files that may be gone asks about (main thread)
extern std::function<void(const QStringList &paths)> g_recordSweepHook;
// [own3-613] tests: on the look's thread, before each record is looked at (its first path): a drive that answers slowly
extern std::function<void(const QString &path)> g_recordLookHook;

struct DisposeJob {
    QString id, name;
    bool planned = false;          // true: the paths come from listDisk(plan) when the job runs
    DiskPlan plan;
    QStringList paths, pruneDirs;  // !planned: these paths, then these folders when empty
    // [del2]
    bool listOnly = false;         // planned: only the look (paths, pruneDirs, stamps in the outcome), nothing removed
    ListLimits limits;             // planned: for the look; both: claims are never taken
    Stamps stamps;                 // !planned, not empty: a path goes only when it is still what it was (a folder:
                                   // every file in it), else what still is goes one by one
    QString save;                  // !planned with stamps: every path strictly below this folder (empty: not checked)
    QHash<QString, ContentRule> content;   // [after2] not empty: every path goes only by deleteByContent (needs save)
    // [del-611] the drive the download's folder was on when the delete was asked for (mx::storageRootOf): another drive
    // at that place now, or none, and nothing is looked at or deleted (DisposeDone::away)
    QString drive;
    // [del-611] a delete of an earlier session that is looked at now: without a drive that tells itself from any other
    // (no identity: a network share, a file system without one) nothing of it is deleted (DisposeDone::unproven)
    bool resumed = false;
    // [own3-613] only the folders a delete left (pruneDirs; paths empty): each only below save with no link on the way
    // (a folder renamed away and a link put in its place between two tries or two starts), and only when empty
    bool dirsOnly = false;
    QStringList goneBefore;        // [own3-613] names its earlier tries removed in those folders: still its own while they
                                   // are being deleted (trash::deletePending), never a file of the user's by that name
};

struct DisposeDone {
    trash::Result result;
    QString folder;                // where the download's data was
    int listed = 0;                // paths the job was to remove
    QStringList pruned;            // folders removed because they were empty
    QStringList waitDirs;          // [del-611] own folders that hold only names of what this job deleted (Windows: a handle
                                   // elsewhere keeps a name until it closes), [own2-612] or that are open elsewhere so
                                   // that they cannot go now: a later try removes them
    qint64 listMs = 0, disposeMs = 0;
    bool stopped = false;          // stop() came first: not everything was looked at
    // [del-611] nothing looked at, nothing removed:
    bool away = false;             // the folder of the data is not there (a drive taken out, a share not reachable; with
                                   // no drive noted also deleted: the caller tells), or another drive is at its place
    bool otherDrive = false;       // away: the folder is there, on another drive than the one noted
    bool folderGone = false;       // the folder is not there and the noted drive is (mx::fileFate: Deleted)
    QString drive;                 // [del-611] the drive of the folder now (noted by a look for the entry)
    QStringList unproven;          // [del-611] not deleted: a stamp of an earlier session that does not tell which file
                                   // it was (FileStamp::proves), or everything a resumed look found on a drive without
                                   // an identity
    // [del2]
    QString refused;               // the plan was refused (planProblem): nothing looked at, nothing removed
    QStringList paths, pruneDirs;  // listOnly: what the look found
    Stamps stamps;
    int skipped = 0;               // stamped paths not taken: changed, claimed, below a link, outside the folder
    QStringList kept;              // [after2] content paths that stay, with keptWhy (same order)
    QStringList keptWhy;
};

// One delete: the look at the disk (planned jobs), the deletes, the empty folders. Any
// thread; `stop` (may be null) ends it after the path it is at. [own2-612] `closing` (may be null; `stop` too): a long
// read for a proof (a file of zeros) ends, the file stays, and the outcome says stopped; deletes go on
DisposeDone runDispose(const DisposeJob &job, const std::atomic<bool> *stop = nullptr, const std::atomic<bool> *closing = nullptr);

class Disposer {
public:
    Disposer();
    ~Disposer();   // waits for the job that runs; what still waits is dropped
    // run `job` after the ones before it; `done` on the thread of `context`, which must outlive the Disposer
    void submit(const DisposeJob &job, QObject *context, std::function<void(const DisposeJob &, const DisposeDone &)> done);
    // jobs submitted and not done yet
    int pending() const { return m_pending.load(); }
    // wait at most ms (negative: as long as it takes) for every job to end; true when none is left
    bool wait(int ms);
    // what runs ends after the path it is at, what waits is not started (its done still comes, with stopped)
    void stop()
    {
        m_closing = true;
        m_stop = true;
    }
    // [own2-612] the program closes: a read for a proof ends within a MiB (runDispose's `closing`), deletes go on
    void closing() { m_closing = true; }

private:
    QThreadPool m_pool;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_closing{false};
    std::atomic<int> m_pending{0};
};

} // namespace mx::engine

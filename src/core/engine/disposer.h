// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine [del-1]: the files of a deleted download go on a thread of their own.
//
// A delete is decided on the main thread (Download::diskPlan(): what the download is, without a look at the disk) and
// done here once its files are free: what is on the disk is looked at then (listDisk(), the rules of
// Download::diskInfo()), not at the click, so a file libtorrent made after the click (its last writes when the torrent
// stops) goes too. The trash moves and the folders left empty go on the same thread, one delete after the other in the
// order they were asked for; the outcome comes back on the main thread.
#pragma once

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
    bool operator==(const FileStamp &o) const { return size == o.size && mtimeMs == o.mtimeMs && link == o.link && target == o.target; }
};
using Stamps = QHash<QString, FileStamp>;
FileStamp stampOf(const QString &path);
QVariantMap stampsToVariant(const Stamps &s);
Stamps stampsFromVariant(const QVariantMap &m);

// [del2] what else a delete must respect, decided on the main thread
struct ListLimits {
    QStringList claims;      // paths (files or folders) other downloads claim: never taken, and not ours in a folder
    qint64 notAfterMs = 0;   // > 0: only files last modified at or before this (ms since the epoch); links stay
};
// [del2] the time a delete gives libtorrent's last writes and the file system's time steps (FAT: 2 s) after the moment
// after which nothing of the download can have been written (the torrent left the session, the record was written)
constexpr qint64 kWriteAllowanceMs = 5000;

// [del2] a relative path of a plan: not empty, not absolute (no leading slash, drive letter or UNC), no "", "." or ".."
// part with either slash
bool safeRelative(const QString &rel);
// [del2] empty when every path of the plan is safe; else why the whole plan is refused (nothing is deleted)
QString planProblem(const DiskPlan &plan);
// [del2] the same key for the same path (cleaned, '/', case folded on Windows)
QString pathKey(const QString &path);

// What is on the disk by a plan: the files the download made (paths, its top folder as one when that folder holds
// nothing else), the files that stay (kept) and, in pruneDirs, the folders of the torrent to remove afterwards when
// they are then empty (longest first). Any thread. [del2] Nothing when planProblem(); never a file below a symbolic link
// or junction between the save folder and it, never a folder at a file's path, nothing `limits` excludes; stamps (may
// be null) gets what each path was (every file inside a folder that goes as one).
enum class ListMode {
    Full,       // everything, with di.trash (whether every path can go to the trash)
    KeptOnly,   // only what stays (kept, keptWhy, inPlaceFile): a look at those files and nothing else
    Dispose     // paths and pruneDirs for the delete itself (no di.trash)
};
DownloadDiskInfo listDisk(const DiskPlan &plan, QStringList *pruneDirs = nullptr, ListMode mode = ListMode::Full,
                          const ListLimits &limits = {}, Stamps *stamps = nullptr);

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
};
struct ContentRule {
    qint64 maxSize = -1;
    QList<ContentPart> parts;
    bool emptyOk = false;          // a file of 0 bytes goes (the conditions on it are the caller's)
    // the file when libtorrent closed it (takeIdentity)
    bool identity = false;
    quint64 dev = 0, ino = 0;
    qint64 size = -1, mtimeNs = 0, ctimeNs = 0, takenMs = 0;
};
bool takeIdentity(const QString &path, ContentRule *rule);
// what the content check found (tests and the log)
enum class ContentVerdict { Deleted, Kept };
ContentVerdict deleteByContent(const QString &save, const QString &path, const ContentRule &rule, const std::atomic<bool> *stop, QString *why);
bool contentFits(const std::function<bool(qint64, char *, qint64)> &read, qint64 size, const ContentRule &rule,
                 const std::atomic<bool> *stop, QString *why);   // the rule through a reader (Windows)
extern std::function<void(const QString &path)> g_contentReadHook;   // tests: after the first block of a file is read

struct DisposeJob {
    QString id, name;
    bool planned = false;          // true: the paths come from listDisk(plan) when the job runs
    DiskPlan plan;
    QStringList paths, pruneDirs;  // !planned: these paths, then these folders when empty
    bool forGood = false;          // where there is no trash: deleted for good (the question said so)
    bool direct = false;           // FileRemoval::Delete: for good, never to the trash
    // [del2]
    bool listOnly = false;         // planned: only the look (paths, pruneDirs, stamps in the outcome), nothing removed
    ListLimits limits;             // planned: for the look; both: claims are never taken
    Stamps stamps;                 // !planned, not empty: a path goes only when it is still what it was (a folder:
                                   // every file in it), else what still is goes one by one
    QString save;                  // !planned with stamps: every path strictly below this folder (empty: not checked)
    QHash<QString, ContentRule> content;   // [after2] not empty: every path goes only by deleteByContent (needs save)
};

struct DisposeDone {
    trash::Result result;
    QString folder;                // where the download's data was
    int listed = 0;                // paths the job was to remove
    QStringList pruned;            // folders removed because they were empty
    qint64 listMs = 0, disposeMs = 0;
    bool stopped = false;          // stop() came first: not everything was looked at
    // [del2]
    QString refused;               // the plan was refused (planProblem): nothing looked at, nothing removed
    QStringList paths, pruneDirs;  // listOnly: what the look found
    Stamps stamps;
    int skipped = 0;               // stamped paths not taken: changed, claimed, below a link, outside the folder
    QStringList kept;              // [after2] content paths that stay, with keptWhy (same order)
    QStringList keptWhy;
};

// One delete: the look at the disk (planned jobs), the moves to the trash or the deletes, the empty folders. Any
// thread; `stop` (may be null) ends it after the path it is at.
DisposeDone runDispose(const DisposeJob &job, const std::atomic<bool> *stop = nullptr);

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
    void stop() { m_stop = true; }

private:
    QThreadPool m_pool;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_pending{0};
};

} // namespace mx::engine

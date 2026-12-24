// SPDX-License-Identifier: GPL-3.0-or-later
// [hash-1] Background work that must not be felt: the priority of the calling THREAD (never of the
// process) for the CPU and for the disk, and a file reader that leaves the disk cache to other programs.
#pragma once

#include <QtCore/QFile>
#include <QtCore/QString>

#include <memory>
#include <vector>

namespace mx::background {

enum class Level {
    Low,    // behind the window and the downloads, still at once: a finished download's own hashes, the folder scan
    Idle,   // only what nothing else wants: hashing the shared folders
};

// Lowers the calling thread; once per thread and level (cheap to repeat). There is no way back (Linux
// does not allow it without rights): use it on threads of a pool of their own.
//   Linux    nice + SCHED_BATCH, ioprio (idle class for Idle, lowest best-effort for Low)
//   Windows  THREAD_MODE_BACKGROUND_BEGIN for Idle (CPU, disk and memory priority), below normal for Low
//   macOS    QoS background / utility, throttled disk reads
// false: the system refused a part of it (the work still runs).
bool lowerThread(Level level);

// What lowerThread() did to the calling thread, for the tests and the log: "nice 19, io idle".
QString threadPriorityText();

// Sequential reader in blocks. Linux: pages that were not in the disk cache before the read are dropped
// again after it, so reading a terabyte does not push out what other programs keep there; pages that were
// there stay. The next block is read ahead while the caller works on this one. macOS: not cached. Windows:
// the thread's background mode makes its pages the first ones the system reuses.
class Reader {
public:
    explicit Reader(qint64 blockSize = 2 * 1024 * 1024);
    ~Reader();
    Reader(const Reader &) = delete;
    Reader &operator=(const Reader &) = delete;

    // end >= 0: nothing at or after it is read or read ahead ([hash-612] Verify File's parts)
    // [hash-614] a file under a hold (holdFiles: a rename runs there) is not opened: false with held() true
    bool open(const QString &path, qint64 offset = 0, qint64 end = -1);
    void close();                       // nothing stays open: the file can be moved or deleted meanwhile
    bool isOpen() const { return m_file.isOpen(); }
    bool held() const { return m_held; }   // the last open() was refused for a hold
    qint64 read(char *buf);             // up to one block; 0 = end, -1 = error. `buf` holds blockSize bytes
    qint64 offset() const { return m_pos; }
    QString errorString() const { return m_error; }

private:
    void dropCached();
    void unlist();                      // [hash-614] out of the list of open files
    void look(qint64 from, std::vector<unsigned char> *resident);   // which pages of the block are cached now

    QFile m_file;
    QString m_error;
    QString m_listed;                   // [hash-614] its path in the list of open files (openUnder), empty: not listed
    bool m_held = false;
    const qint64 m_block;
    qint64 m_pos = 0;
    qint64 m_end = -1;
    [[maybe_unused]] qint64 m_dropFrom = -1;             // the block read last, not yet dropped
    std::vector<unsigned char> m_now, m_next;   // pages of the block read last / of the next one
    [[maybe_unused]] qint64 m_nextFrom = -1;   // Linux only
};

// Pages of the file in the disk cache, 0 ... 1; -1 where the system cannot say (tests, measurements).
double cachedShare(const QString &path);

// [hash-614] The files the Readers of this process have open, and holds on paths. On Windows a file a Reader has
// open cannot be renamed or deleted, nor can a folder above it (QFile opens without FILE_SHARE_DELETE), so a
// rename on the disk holds the path first: no Reader opens a file at or under it until it is released, and
// mx::HashGate makes the jobs that read one close it at their next block. Paths as QDir::cleanPath gives them;
// case is ignored where the file system ignores it (Windows, macOS). Thread-safe.
int openUnder(const QString &path);          // Readers with a file at or under `path` open (or opening) now
quint64 holdFiles(const QString &path);      // a token for releaseFiles(); never 0
void releaseFiles(quint64 token);
bool heldFile(const QString &path);          // at or under a path that is held now

} // namespace mx::background

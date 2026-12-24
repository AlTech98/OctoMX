// SPDX-License-Identifier: GPL-3.0-or-later
// [hash-1] What the library's hashing threads ask between two blocks of a file: may they go on, and how
// long does the disk rest first. Paused by the user, held back while a finished download's own hashes are
// computed, slower while downloads run or a torrent is checked (never stopped by those: hashing the
// shares always goes on), and not faster than the user's limit. Thread-safe, no Qt event loop needed.
// [hash-612] And not faster than the disk allows while other programs use it or memory is short: one
// DiskLoad per disk, stepped in pace() at most twice a second while something is read (no thread, no timer,
// no work while nothing is read). [hash-612c] Only with setByDisk(true) (library/hashByDisk, off by default in
// 6.12 until a real Windows has shown it right): off, no DiskLoad is made and the system is asked nothing; the
// pacing is that of 6.11, and asked jobs (Verify File) are held by nothing.
#pragma once

#include "mx/disk_load.h"

#include <QtCore/QString>
#include <QtCore/QtGlobal>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

namespace mx {

class HashGate {
public:
    enum class Load { None, Downloads, Check };
    // One file being hashed. prompt = somebody waits for its hashes (a download just finished): it
    // neither pauses nor rests, also when it was started as a file of the shares.
    // last = torrents built of the shared files (bt/seedLibrary): they wait until the library has read all
    // of its own, so that only one of the two reads the disk.
    // asked = the user waits for it (Verify File): no pause, no rest, not the user's hashing limit; only what
    // the disk allows (others, memory) holds it back, and only with setByDisk(true).
    struct Job {
        explicit Job(bool last = false, bool asked = false) : last(last), asked(asked) {}
        std::atomic<bool> prompt{false};
        std::atomic<bool> cancelled{false};
        const bool last;
        const bool asked;
        mutable std::atomic<int> disk{-1};       // [hash-612] what onFile() found; -1 = none (no disk control)
        mutable QString path;                    // [hash-612c] the file of onFile(), under the gate's lock: its
                                                 // disk is looked up when the control is switched on meanwhile
    };

    HashGate();
    ~HashGate();

    void setPaused(bool on);                     // the user's pause
    void setLimit(qint64 bytesPerSec);           // 0 = none; one limit for all threads together
    void setLoad(Load load);                     // what the download engine is doing
    void setPromptJobs(int n);                   // finished downloads being hashed right now
    void setBulkJobs(int n);                     // shared files the library reads now or still has to read
    void promote(Job &job);                      // it became prompt
    void cancel(Job &job);                       // only this job: its waits return false
    void cancel();                               // the program ends: every wait returns false
    void reset();                                // ... and starts again (Library::start)

    // [hash-612c] the control by the disk (off: as 6.11). Switched while jobs read: a job finds its disk at its
    // next block, a job that waits for its disk goes on at once when it is switched off
    void setByDisk(bool on);
    bool byDisk() const;
    // [hash-612] the job reads this file from now on: with the control on, the disk below it is looked up (once
    // per file system); off, only the path is kept
    void onFile(const Job &job, const QString &path);
    // [hash-614] as onFile() for a job of one file, unless setPath() gave it a path already (its file was renamed
    // before the job began): the path it reads
    QString startFile(const Job &job, const QString &path);
    // a disk read in the last 3 s gives way now (others, memory, slow): the hashing note says so
    bool diskBusy() const;
    void setSystem(std::shared_ptr<DiskSystem> system);   // tests: a fake disk and clock (before any onFile)
    qint64 diskRate(const Job &job) const;               // tests: bytes a second, 0 = no limit of the disk's
    DiskLoad::State diskState(const Job &job) const;     // tests
    int diskCount() const;                               // tests: controllers made (0 while the control was off)
    // tests: what the last pace() that let its job go on waited for; every deadline counted from its start, in us
    // (0: that deadline did not apply), and how long it really took
    struct Waited {
        qint64 restUs = 0, limitUs = 0, diskUs = 0, holdUs = 0;
        qint64 untilUs = 0;     // the latest of them: what it waited for
        qint64 tookUs = 0;      // from its start until it let the job go on (the clock's oversleep is in here)
        qint64 diskRate = 0;    // the disk's rate it used (bytes a second), 0 = none
        int waits = 0;          // how often it waited on the condition variable
    };
    Waited lastWait() const;

    // [hash-614] A rename on the disk (Rename... of a download): until release(), every job whose file (onFile) is at or
    // under `path` stands still (mustWait, also prompt and asked jobs: on Windows a file that is read cannot be renamed),
    // a job resting after a block goes on to close it at once, and no mx::background::Reader opens a file there. The
    // caller waits for background::openUnder(path) to be 0. A file renamed meanwhile is read on under its new name
    // when its owner says so with setPath() before the release (the library does: Library::renamePaths).
    quint64 hold(const QString &path);
    void release(quint64 token);
    void setPath(const Job &job, const QString &path);
    QString pathOf(const Job &job) const;        // the file of onFile() or setPath(); empty before onFile()

    // True while the job has to stand still: the caller closes the file and calls wait().
    bool mustWait(const Job &job) const;
    bool wait(const Job &job);                   // until it may go on; false = cancelled
    // After a block of `bytes` that took workUs to read and hash, readUs of it waiting for the disk:
    // rests as long as it must. False = cancelled.
    bool pace(const Job &job, qint64 bytes, qint64 workUs, qint64 readUs);

    // The rest after a block. The disk gets at least as much time for others as this read took; while
    // downloads run hashing works a quarter of the time, during a check a tenth. At most 5 seconds, so
    // a slow disk does not stop it.
    static qint64 restUs(Load load, qint64 workUs, qint64 readUs);

private:
    struct Disk;
    bool mustWaitLocked(const Job &job) const;
    void stepDisk(std::unique_lock<std::mutex> &l, Disk &d);
    int attach(std::unique_lock<std::mutex> &l, const QString &path);   // the disk's index; lock held on return

    mutable std::mutex m_mutex;
    std::condition_variable m_cond;
    bool m_paused = false;
    bool m_cancelled = false;
    int m_promptJobs = 0;
    int m_bulkJobs = 0;
    Load m_load = Load::None;
    qint64 m_limit = 0;
    qint64 m_freeAtUs = 0;                       // the speed limit: when the bytes so far are paid for
    bool m_byDisk = false;
    Waited m_lastWait;
    std::shared_ptr<DiskSystem> m_system;
    std::vector<std::unique_ptr<Disk>> m_disks;  // index = Job::disk; never shrinks while the gate lives
};

} // namespace mx

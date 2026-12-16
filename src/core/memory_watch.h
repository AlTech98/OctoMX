// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-11] OctoMX core: MemoryWatch: what the program holds in memory, in the log and in a small state
// file, so that an unexpected stop (the system ending the program for lack of memory leaves no crash
// file) can be explained afterwards.
//  * every few minutes (and at once when the process grew by a clear step) a line "memory: ..." with
//    the process (in use, peak), the computer (free of total), open files, threads, and the biggest
//    tables the parts of OctoMX count (library, downloads, searches, each network);
//  * a warning when the process keeps growing for hours or passes a share of the computer's memory,
//    naming what grew most;
//  * <profile>/octomx.state, written every minute and when heavy work starts: the same numbers, what
//    runs (verifications, hashing, ...) and the last memory lines. The next start reads it before it
//    writes its own (lastRecord()); the problem report shows it under "Last stop".
#pragma once

#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QStringList>
#include <QtCore/QTimer>

#include <functional>

#include "mx/types.h"

namespace mx {

// [iss-11] #37 a program this one started (the I2P router, octomx-i2p): its own memory
struct ChildProcess {
    QString name;
    qint64 inUse = -1;
};

struct ProcessMemory {
    qint64 inUse = -1;        // bytes resident (Linux / macOS RSS, Windows working set)
    qint64 peak = -1;         // the most it has been
    qint64 privateBytes = -1; // Windows: the private bytes (committed, what the system has to keep for it)
    qint64 machineTotal = -1;
    qint64 machineFree = -1;  // available to programs (Linux MemAvailable)
    qint64 swapTotal = -1, swapFree = -1;   // Linux
    int openFiles = -1;       // file descriptors / handles
    int fileLimit = -1;       // Linux / macOS: the most it may have open (RLIMIT_NOFILE, soft); -1 none known
    int threads = -1;
    // Linux: what systemd-oomd decides on. The pressure (PSI, the share of time tasks waited for memory,
    // averages over 10 s and 60 s) of the system and of the program's cgroup, and the cgroup's size
    QString pressure;         // "some 0.00/0.00, full 0.00/0.00" (avg10/avg60, %)
    QString cgroup;           // the cgroup's last part ("app-octomx-1234.scope")
    qint64 cgroupCurrent = -1, cgroupMax = -1, cgroupHigh = -1;   // -1: none (no limit)
    QString cgroupPressure;
    QList<ChildProcess> children;
    static ProcessMemory now();
    // the open file limit raised to what the system allows (Linux, macOS); the result, for the log
    static QString raiseFileLimit();
    static constexpr qint64 kMaxFileLimit = 65536;   // [iss-11] L-a the most it raises to
    // [freeze-611] Linux (glibc): at most kMallocArenas memory pools of the allocator, set before any thread
    // starts. With a pool per thread (up to 8 per processor, 34 here) each pool kept the memory freed in it:
    // in 36 minutes the memory in use stayed at 46 to 47 MB while the pools grew from 69 to 113 MB and the
    // program from 117 to 135 MB; with 2 pools they stayed at 59 MB and the program went from 106 to 113 MB.
    // A limit the user set (MALLOC_ARENA_MAX, GLIBC_TUNABLES) is kept. The limit set, or 0 when none was.
    static int limitAllocatorArenas();
    static constexpr int kMallocArenas = 2;
};

class MemoryWatch : public QObject {
    Q_OBJECT
public:
    using Source = std::function<QList<MemoryUse>()>;
    using Work = std::function<QString()>;   // what runs now, one short line ("verifying 2 files, 14 waiting")

    explicit MemoryWatch(const QString &profileDir, QObject *parent = nullptr);
    ~MemoryWatch() override;

    void addSource(const Source &s) { m_sources << s; }
    void setWork(const Work &w) { m_work = w; }
    // caches that can be given back when the computer runs short of memory (less than 10 % free):
    // called at most every 10 minutes, then the heap is trimmed (Linux)
    void addRelief(const std::function<void()> &f) { m_reliefs << f; }
    // the record the last session left (read once, before start() writes this session's)
    static QString readRecord(const QString &profileDir);
    static QString recordPath(const QString &profileDir);

    void start(int lineEveryMs = 5 * 60 * 1000, int recordEveryMs = 60 * 1000);
    void stop();
    // heavy work starts (a verification, a library scan): the state file now, at most every 10 s
    void noteWork(const QString &what);
    // the same for the watch of this process, from anywhere on the main thread (no-op without one)
    static void note(const QString &what);
    // one line now (tests, the 1 min check when it grew by a step)
    QString line();
    QStringList lastLines() const { return m_lines; }
    void writeRecord(const QString &reason);
    // tests: the thresholds
    void setStep(qint64 bytes) { m_step = bytes; }

private:
    void check();
    QList<MemoryUse> collect() const;
    void judge(const ProcessMemory &m, const QList<MemoryUse> &uses);
    void relieve(const ProcessMemory &m);
    void warnFiles(const ProcessMemory &m);

    QString m_profile;
    QList<Source> m_sources;
    QList<std::function<void()>> m_reliefs;
    qint64 m_lastReliefMs = -1;
    Work m_work;
    QTimer m_lineTimer, m_recordTimer;
    QStringList m_lines;            // the last few memory lines (for the state file)
    qint64 m_lastLineInUse = 0;
    qint64 m_step = 256LL * 1024 * 1024;
    qint64 m_lastWorkRecordMs = 0;
    QElapsedTimer m_clock;
    QDateTime m_since;
    // long growth: one sample per hour of the process size and the counted tables
    struct Hour { qint64 inUse = 0; QHash<QString, qint64> bytes; };
    QList<Hour> m_hours;
    qint64 m_nextHourMs = 0;
    qint64 m_lastWarnMs = -1;
    qint64 m_lastFileWarnMs = -1;   // [iss-11] #37
    QString m_lastWork;
};

// "1.2 GB", "340 MB", "12 KB"
QString memText(qint64 bytes);

} // namespace mx

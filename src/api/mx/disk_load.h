// SPDX-License-Identifier: GPL-3.0-or-later
// [hash-612] Hashing that adapts by itself (issue #60): one controller per disk decides how fast the shared
// files are read from it, from what the system says about that disk (its traffic, all programs together),
// about this program's own traffic, and about memory. The user's limit stays the ceiling, the pause stays the
// pause. [hash-612c] Used only with library/hashByDisk (off by default in 6.12, HashGate::setByDisk). The
// controller is a plain class (time and numbers in, a rate out) so that the tests drive it with a fake disk and
// a fake clock; HashGate steps it while something is read, never else.
#pragma once

#include <QtCore/QString>

#include <memory>
#include <vector>

namespace mx {

// The traffic of one disk since some start, all programs together. Only differences of two of them mean
// anything; a counter that went back (a wrap, a disk taken away and another one in its place) is skipped.
struct DiskCounters {
    quint64 readBytes = 0, writeBytes = 0;
    quint64 readOps = 0, writeOps = 0;
};

// What the system tells. The real one per platform (DiskSystem::real()), a fake one in the tests.
//   Linux    /proc/diskstats of the whole disk below the file system (partitions, dm-crypt and LVM on one
//            disk followed down; RAID and pools of several disks have none), /proc/self/io, /proc/pressure
//            and /proc/meminfo
//   Windows  the PhysicalDisk performance counters (PDH, by their language-neutral names), the process's
//            I/O counters, the memory load
//   macOS    the statistics of the IOBlockStorageDriver below the volume, the process's disk I/O, the
//            memory pressure level
class DiskSystem {
public:
    struct Disk {
        QString key;            // tells disks apart; never shown or logged (it names a device of the user)
        QString kind;           // for the log: "ssd", "hdd", "nvme", "usb", "network", "unknown"
        QString scheduler;      // for the log, where the system says it (Linux): "mq-deadline", "none"
        bool counters = false;  // its traffic can be read: else the read time decides (fallback)
    };
    virtual ~DiskSystem() = default;
    virtual Disk diskOf(const QString &path) = 0;
    virtual bool counters(const Disk &disk, DiskCounters *out) = 0;
    // bytes this process read from and wrote to the disks (all of them) since it started; false: not known
    virtual bool ownBytes(quint64 *read, quint64 *written) = 0;
    // memory is short: programs wait for pages (Linux: pressure, or little available where the kernel has no
    // pressure numbers; Windows: memory load 90 %; macOS: the pressure level warn or critical)
    virtual bool memoryShort() = 0;
    virtual qint64 nowMs();     // a steady clock (a fake one in the tests)

    static std::shared_ptr<DiskSystem> real();
#if defined(MX_DISK_TEST_HOOKS) && defined(Q_OS_WIN)
    // [hash-613] tests only: a new real system that loads the counters' library by this name (one that is not
    // there: the path without counters)
    static std::shared_ptr<DiskSystem> realForTest(const wchar_t *pdhName);
#endif
};

// One disk. step() every half second while something is read from it:
//   memory short        halve, never below 2 MB/s (hashing never stops, as before)
//   others use the disk a tenth of what this disk does (at least 5 MB/s): another program does not
//                       notice it, also where the disk's scheduler ignores priorities ("none", NVMe, USB)
//   no counters         the same tenth when our own reads take more than twice their quiet time
//   free                +25 % (at least 4 MB/s) a step; past what the disk has done: no limit of its own
//                       (the gate's rest after each block stays, and the user's limit, which the gate applies
//                       on top: the ceiling for hashing, not for Verify File)
//   nothing read        no change; a gap of more than 5 s (a pause, the computer asleep): nothing compared
// [hash-612c] Others that read along with us (a virus scanner reads what we read, Windows Defender each file a
// program opens) would hold hashing at a tenth for a whole library. So the controller looks: 5 s after others
// were seen, and every 30 s while they are or while a follower is known, it holds all reads of the gate from
// this disk for 1 s (the probe). Others that stay below the line while we read nothing follow our reads: what
// they read per byte of ours (at most 2 bytes) is learnt and, with half as much again for its swings, taken off
// what is seen of others while we read. What is left above the line is another program: a tenth. Others that
// go on while we read nothing are another program, as before. Costs: 1 s in 30 of hashing while others are
// seen or a follower is known; while a follower is known, a program that reads less than half of the
// follower's share is noticed at the next probe (30 s at most) instead of within half a second.
// All of this program's traffic counts as its own (downloads, uploads, checks): it never makes hashing slower
// here (the gate's "slower while downloads run" does that, and the two do not multiply: both are deadlines).
class DiskLoad {
public:
    enum class State { Free, Others, Memory, Slow };
    struct Window {
        qint64 nowMs = 0;
        bool counters = false;               // `disk` was read
        DiskCounters disk;
        bool ownKnown = false;               // ownRead/ownWritten were read
        quint64 ownRead = 0, ownWritten = 0; // this process, all disks
        quint64 hashed = 0;                  // read through the gate from this disk since it was first seen
        std::vector<double> usPerMiB;        // read time of the whole blocks read since the last step
        bool memoryShort = false;
    };

    static constexpr qint64 StepMs = 500;
    static constexpr qint64 GapMs = 5000;                    // longer: nothing compared
    static constexpr double MiB = 1024.0 * 1024.0;
    static constexpr double Floor = 2 * MiB;                 // memory short
    static constexpr double MinShare = 5 * MiB;              // others work
    static constexpr double OthersBytes = 4 * MiB;           // a second, reading or writing
    static constexpr double OthersOps = 100;                 // reads a second, beyond a tenth of our own
    static constexpr qint64 ProbeMs = 1000;                  // [hash-612c] reading nothing, to see the others alone
    static constexpr qint64 ProbeFirstMs = 5000;             // after others were first seen
    static constexpr qint64 ProbeGapMs = 30000;              // while others are seen or a follower is known
    static constexpr double FollowMax = 2.0;                 // bytes of a follower per byte of ours, at most
    static constexpr double FollowMargin = 1.5;              // what is taken off: the follower's share and half again

    explicit DiskLoad(const QString &kind = QString());

    bool step(const Window &w);                 // true: the state changed
    qint64 rate() const { return qint64(m_rate); }   // bytes a second; 0 = no limit of its own
    State state() const { return m_state; }
    double capacity() const;                    // the most this disk was seen to do, or a guess by its kind
    double share() const;                       // what is left to hashing while others work
    // the last window, for the tests and the log: others' traffic a second
    double othersRead() const { return m_othersRead; }
    double othersWritten() const { return m_othersWritten; }
    double othersOps() const { return m_othersOps; }
    // [hash-612c] until when every read from this disk waits (a probe); in the clock of the windows
    qint64 holdUntilMs() const { return m_probing ? m_holdUntil : 0; }
    double follow() const { return m_follow; }   // bytes others read per byte of ours, while they follow us; 0: none

    static double guessCapacity(const QString &kind);

private:
    void baseline(const Window &w);

    double m_seed;
    double m_learned = 0;
    // bytes of one of our read operations, learnt where we were nearly alone on the disk (128 KiB at first: our
    // operations rather overcounted than others' reads seen where there are none)
    double segment() const;
    std::vector<double> m_segments;
    double m_rate;                    // 0 = open
    State m_state = State::Free;
    bool m_started = false;
    qint64 m_lastMs = 0;
    bool m_lastCounters = false;
    DiskCounters m_last;
    bool m_lastOwnKnown = false;
    quint64 m_lastOwnRead = 0, m_lastOwnWritten = 0, m_lastHashed = 0;
    // our writes reach the disk later (the system writes them back within about 30 s): what is not yet seen
    double m_writeCredit = 0;
    std::vector<double> m_ownWrites;  // of the last 35 s, one entry a step
    double m_quiet = 0;               // fallback: the lowest median read time per MiB seen
    double m_othersRead = 0, m_othersWritten = 0, m_othersOps = 0;
    // [hash-612c] the probe and the follower
    bool m_probing = false;
    qint64 m_holdUntil = 0;
    qint64 m_probeAt = 0;             // 0 = none planned
    qint64 m_othersSeenMs = 0;        // when others were last a reason (0: never)
    double m_sumOthersRead = 0, m_sumOthersOps = 0, m_sumOurs = 0;   // since the last probe, windows in which we read
    double m_follow = 0, m_followOps = 0;
};

const char *diskLoadStateName(DiskLoad::State s);   // "free", "others", "memory", "slow" (the log)

} // namespace mx

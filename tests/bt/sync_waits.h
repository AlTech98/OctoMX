// SPDX-License-Identifier: GPL-3.0-or-later
// [flaky-1] How long the threads of a test program wait for the disk to confirm synced writes.
//
// OctoMX syncs what it records ([safe-1]: the stored record of a download never claims a byte that is
// not on the disk), and a stop or a start waits for those syncs as long as they take. How long one takes
// depends on what the other programs of the machine write: from 3 ms to over 2 s on a busy machine
// (strace: a stop of 7 s spent 6.5 s in 14 syncs; a start waited 9 s for the syncs of 4 restored
// torrents). A test that bounds the time of a stop or a start bounds it without these waits.
//
// Linux: fsync and fdatasync are defined here, in the test program, so they come before the C
// library's for every library of the program; each call is timed and passed on. Include this header in
// one source file of a test program only. Other systems: nothing is counted (0), the bound is as strict
// as without this header.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QMutex>
#include <QtCore/QThread>

#include <atomic>
#include <chrono>
#include <utility>

#ifdef Q_OS_LINUX
#include <dlfcn.h>
#endif

namespace syncwaits {

inline QMutex &mutex()
{
    static QMutex m;
    return m;
}
inline qint64 clockNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
struct Thread {
    qint64 waitedNs = 0;   // all its waits for a sync that ended
    qint64 sinceNs = -1;   // the one it waits for now: since when
    qint64 calls = 0;      // [eng-1] its syncs, started
};
inline QHash<Qt::HANDLE, Thread> &perThread()
{
    static QHash<Qt::HANDLE, Thread> h;
    return h;
}

// per thread, how long it waited for syncs until now (ns), the one it waits for now included
using Count = QHash<Qt::HANDLE, qint64>;
inline Count now()
{
    QMutexLocker lock(&mutex());
    const qint64 t = clockNs();
    Count c;
    for (auto it = perThread().cbegin(); it != perThread().cend(); ++it)
        c.insert(it.key(), it->waitedNs + (it->sinceNs >= 0 ? t - it->sinceNs : 0));
    return c;
}
// the most one thread waited for syncs between two counts (ms)
inline qint64 mostOneThreadMs(const Count &before, const Count &after)
{
    qint64 most = 0;
    for (auto it = after.cbegin(); it != after.cend(); ++it) most = qMax(most, it.value() - before.value(it.key()));
    return most / 1000000;
}
// how long one thread waited for syncs between two counts (ms): for the main thread, where a stream is served and
// the core shuts down, QThread::currentThreadId() called there
inline qint64 threadMs(const Count &before, const Count &after, Qt::HANDLE thread)
{
    return (after.value(thread) - before.value(thread)) / 1000000;
}
// [eng-1] how many syncs the threads of the program started until now (Linux; elsewhere 0)
inline qint64 calls()
{
    QMutexLocker lock(&mutex());
    qint64 n = 0;
    for (const Thread &th : std::as_const(perThread())) n += th.calls;
    return n;
}

// [seed-611] a slow disk on demand: every sync of the program takes this much longer (ms; 0: as the disk is). For the
// costs of synced writes without depending on what the machine's other programs write
inline std::atomic<int> &extraDelayMs()
{
    static std::atomic<int> ms{0};
    return ms;
}

#ifdef Q_OS_LINUX
inline int timed(int (*real)(int), int fd)
{
    const Qt::HANDLE self = QThread::currentThreadId();
    {
        QMutexLocker lock(&mutex());
        Thread &th = perThread()[self];
        th.sinceNs = clockNs();
        ++th.calls;
    }
    if (const int extra = extraDelayMs().load())
        QThread::msleep(ulong(extra));
    const int r = real ? real(fd) : -1;
    QMutexLocker lock(&mutex());
    Thread &th = perThread()[self];
    th.waitedNs += clockNs() - th.sinceNs;
    th.sinceNs = -1;
    return r;
}
#endif

} // namespace syncwaits

#ifdef Q_OS_LINUX
extern "C" int fsync(int fd)
{
    static const auto real = reinterpret_cast<int (*)(int)>(dlsym(RTLD_NEXT, "fsync"));
    return syncwaits::timed(real, fd);
}
extern "C" int fdatasync(int fd)
{
    static const auto real = reinterpret_cast<int (*)(int)>(dlsym(RTLD_NEXT, "fdatasync"));
    return syncwaits::timed(real, fd);
}
#endif

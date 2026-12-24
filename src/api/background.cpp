// SPDX-License-Identifier: GPL-3.0-or-later
#include "mx/background.h"

#include "mx/ui_text.h"

#include <QtCore/QDir>
#include <QtCore/QHash>
#include <QtCore/QStringList>

#include <atomic>
#include <map>
#include <mutex>

#if defined(Q_OS_WIN)
#include <qt_windows.h>
#elif defined(Q_OS_MACOS)
#include <fcntl.h>
#include <pthread/qos.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(Q_OS_LINUX)
#include <sys/syscall.h>
#endif

namespace mx::background {

namespace {
thread_local int t_level = -1;   // the Level this thread was lowered to

#if defined(Q_OS_LINUX)
// <linux/ioprio.h>, not in every libc
constexpr int IoWhoProcess = 1, IoClassShift = 13, IoClassBestEffort = 2, IoClassIdle = 3;
#endif

bool lowerNow(Level level)
{
#if defined(Q_OS_WIN)
    if (level == Level::Idle) {
        if (SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)) return true;
        return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE) != 0;
    }
    return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL) != 0;
#elif defined(Q_OS_MACOS)
    const bool cpu = pthread_set_qos_class_self_np(level == Level::Idle ? QOS_CLASS_BACKGROUND : QOS_CLASS_UTILITY, 0) == 0;
    const bool io = setiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_THREAD, level == Level::Idle ? IOPOL_THROTTLE : IOPOL_UTILITY) == 0;
    return cpu && io;
#elif defined(Q_OS_LINUX)
    const int tid = int(syscall(SYS_gettid));
    // nice, not SCHED_IDLE: a thread that gets next to no time on a fully busy machine would hold the
    // locks it shares with the window (the event queue, the allocator) for long
    bool ok = setpriority(PRIO_PROCESS, id_t(tid), level == Level::Idle ? 19 : 10) == 0;
    if (level == Level::Idle) {
        sched_param sp{};
        ok = sched_setscheduler(tid, SCHED_BATCH, &sp) == 0 && ok;
    }
    const int io = level == Level::Idle ? (IoClassIdle << IoClassShift) : ((IoClassBestEffort << IoClassShift) | 7);
    ok = syscall(SYS_ioprio_set, IoWhoProcess, tid, io) == 0 && ok;
    return ok;
#else
    Q_UNUSED(level)
    return false;
#endif
}
} // namespace

bool lowerThread(Level level)
{
    if (t_level >= int(level)) return true;
    t_level = int(level);
    return lowerNow(level);
}

QString threadPriorityText()
{
    QStringList out;
#if defined(Q_OS_WIN)
    out << QStringLiteral("priority %1").arg(GetThreadPriority(GetCurrentThread()));
#elif defined(Q_OS_MACOS)
    out << QStringLiteral("qos %1").arg(uint(qos_class_self()));
    out << QStringLiteral("io policy %1").arg(getiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_THREAD));
#elif defined(Q_OS_LINUX)
    const int tid = int(syscall(SYS_gettid));
    out << QStringLiteral("nice %1").arg(getpriority(PRIO_PROCESS, id_t(tid)));
    const int io = int(syscall(SYS_ioprio_get, IoWhoProcess, tid));
    const int cls = io >> IoClassShift;
    out << (cls == IoClassIdle ? QStringLiteral("io idle") : QStringLiteral("io class %1 level %2").arg(cls).arg(io & 0xFF));
#endif
    return out.join(QStringLiteral(", "));
}

// ------------------------------------------------------------------------------------------- [hash-614] open files, holds
namespace {
struct Files {
    std::mutex mutex;
    QHash<QString, int> open;            // path (cleanPath) -> Readers that have it open
    std::map<quint64, QString> holds;    // token -> path
    quint64 next = 0;
    std::atomic<int> holdCount{0};       // read without the lock: no hold, nothing to look up
};

Files &files()
{
    static Files f;
    return f;
}

constexpr Qt::CaseSensitivity kCase =
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    Qt::CaseInsensitive;
#else
    Qt::CaseSensitive;
#endif

QString clean(const QString &path) { return path.isEmpty() ? path : QDir::cleanPath(QDir::fromNativeSeparators(path)); }

// path is dir or lies under it (both clean)
bool atOrUnder(const QString &path, const QString &dir)
{
    if (dir.isEmpty() || !path.startsWith(dir, kCase)) return false;
    return path.size() == dir.size() || dir.endsWith(QLatin1Char('/')) || path.at(dir.size()) == QLatin1Char('/');
}

bool heldLocked(Files &f, const QString &p)
{
    for (const auto &h : f.holds)
        if (atOrUnder(p, h.second)) return true;
    return false;
}
} // namespace

int openUnder(const QString &path)
{
    const QString p = clean(path);
    Files &f = files();
    std::lock_guard<std::mutex> l(f.mutex);
    int n = 0;
    for (auto it = f.open.cbegin(); it != f.open.cend(); ++it)
        if (atOrUnder(it.key(), p)) n += it.value();
    return n;
}

quint64 holdFiles(const QString &path)
{
    Files &f = files();
    std::lock_guard<std::mutex> l(f.mutex);
    const quint64 token = ++f.next;
    f.holds.emplace(token, clean(path));
    ++f.holdCount;
    return token;
}

void releaseFiles(quint64 token)
{
    Files &f = files();
    std::lock_guard<std::mutex> l(f.mutex);
    if (f.holds.erase(token)) --f.holdCount;
}

bool heldFile(const QString &path)
{
    Files &f = files();
    if (f.holdCount.load() == 0 || path.isEmpty()) return false;
    const QString p = clean(path);
    std::lock_guard<std::mutex> l(f.mutex);
    return heldLocked(f, p);
}

// ------------------------------------------------------------------------------------------- Reader
Reader::Reader(qint64 blockSize)
    : m_block(blockSize)
{
}

Reader::~Reader() { close(); }

bool Reader::open(const QString &path, qint64 offset, qint64 end)
{
    close();
    m_held = false;
    {   // [hash-614] listed before the system opens it, and not at all under a hold: a rename that saw no Reader there
        // (openUnder) finds none open while it runs
        Files &f = files();
        const QString p = clean(path);
        std::lock_guard<std::mutex> l(f.mutex);
        if (f.holdCount.load() > 0 && heldLocked(f, p)) {
            m_held = true;
            m_error = MX_TR("the file is being renamed");
            return false;
        }
        ++f.open[p];
        m_listed = p;
    }
    m_file.setFileName(path);
    if (!m_file.open(QIODevice::ReadOnly | QIODevice::Unbuffered) || (offset > 0 && !m_file.seek(offset))) {
        m_error = m_file.errorString();
        m_file.close();
        unlist();
        return false;
    }
    m_pos = offset;
    m_end = end;
    m_nextFrom = -1;
#if defined(Q_OS_MACOS)
    fcntl(m_file.handle(), F_NOCACHE, 1);
#elif defined(Q_OS_LINUX)
    // no read-ahead of the kernel's own: it would put pages of the next block in the cache before
    // look() asks whether they were there (the next block is asked for in read())
    posix_fadvise(m_file.handle(), 0, 0, POSIX_FADV_RANDOM);
#endif
    return true;
}

void Reader::close()
{
    if (!m_file.isOpen()) return;
    dropCached();
#if defined(Q_OS_LINUX)
    if (m_nextFrom >= 0) {   // read ahead, never used
        // [flaky-1] it may still be on its way from the disk: a page under I/O is not dropped, and it stays in the cache
        // once it arrives (a pause right after a read left up to a whole block). Reading a byte of each page waits for it;
        // the pages were asked for already, and with POSIX_FADV_RANDOM the kernel reads nothing more
        const qint64 page = sysconf(_SC_PAGESIZE);
        char byte;
        for (size_t i = 0; i < m_next.size(); ++i)
            if (!(m_next[i] & 1) && pread(m_file.handle(), &byte, 1, off_t(m_nextFrom + qint64(i) * page)) < 0)
                break;   // the file cannot be read: nothing of it is on its way either
        m_dropFrom = m_nextFrom;
        m_now.swap(m_next);
        dropCached();
        m_nextFrom = -1;
    }
#endif
    m_file.close();
    unlist();
}

void Reader::unlist()
{
    if (m_listed.isEmpty()) return;
    Files &f = files();
    std::lock_guard<std::mutex> l(f.mutex);
    auto it = f.open.find(m_listed);
    if (it != f.open.end() && --it.value() <= 0) f.open.erase(it);
    m_listed.clear();
}

void Reader::look(qint64 from, std::vector<unsigned char> *resident)
{
    resident->clear();
#if defined(Q_OS_LINUX)
    const qint64 len = qMin(m_block, m_file.size() - from);
    if (len <= 0) return;
    const qint64 page = sysconf(_SC_PAGESIZE);
    void *map = mmap(nullptr, size_t(len), PROT_READ, MAP_SHARED, m_file.handle(), off_t(from));
    if (map == MAP_FAILED) return;
    resident->resize(size_t((len + page - 1) / page));
    // a file of another user that we cannot write: the kernel answers "all there" and nothing is dropped
    if (mincore(map, size_t(len), resident->data()) != 0) resident->clear();
    munmap(map, size_t(len));
#else
    Q_UNUSED(from)
#endif
}

void Reader::dropCached()
{
#if defined(Q_OS_LINUX)
    if (m_dropFrom < 0) return;
    const qint64 page = sysconf(_SC_PAGESIZE);
    for (size_t i = 0; i < m_now.size();) {
        if (m_now[i] & 1) { ++i; continue; }
        size_t e = i;
        while (e < m_now.size() && !(m_now[e] & 1)) ++e;
        posix_fadvise(m_file.handle(), off_t(m_dropFrom + qint64(i) * page), off_t(qint64(e - i) * page), POSIX_FADV_DONTNEED);
        i = e;
    }
    m_dropFrom = -1;
#endif
}

qint64 Reader::read(char *buf)
{
#if defined(Q_OS_LINUX)
    dropCached();
    if (m_nextFrom == m_pos) m_now.swap(m_next);
    else look(m_pos, &m_now);
    m_nextFrom = -1;
    m_dropFrom = m_pos;
#endif
    const qint64 want = m_end >= 0 ? qBound<qint64>(0, m_end - m_pos, m_block) : m_block;
    qint64 got = 0;
    while (got < want) {
        const qint64 n = m_file.read(buf + got, want - got);
        if (n < 0) {
            m_error = m_file.errorString();
            return -1;
        }
        if (n == 0) break;
        got += n;
    }
    m_pos += got;
#if defined(Q_OS_LINUX)
    if (got == m_block && (m_end < 0 || m_pos < m_end)) {   // the disk works while the caller hashes
        look(m_pos, &m_next);
        if (!m_next.empty()) {
            m_nextFrom = m_pos;
            const qint64 ahead = m_end >= 0 ? qMin(m_block, m_end - m_pos) : m_block;
            const qint64 page = sysconf(_SC_PAGESIZE);   // only the pages asked for are waited for in close()
            m_next.resize(qMin(m_next.size(), size_t((ahead + page - 1) / page)));
            posix_fadvise(m_file.handle(), off_t(m_pos), off_t(ahead), POSIX_FADV_WILLNEED);
        }
    }
#endif
    return got;
}

double cachedShare(const QString &path)
{
#if defined(Q_OS_UNIX)
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() <= 0) return -1;
    const size_t len = size_t(f.size());
    const size_t page = size_t(sysconf(_SC_PAGESIZE));
    void *map = mmap(nullptr, len, PROT_READ, MAP_SHARED, f.handle(), 0);
    if (map == MAP_FAILED) return -1;
#if defined(Q_OS_LINUX)
    std::vector<unsigned char> v((len + page - 1) / page);
#else
    std::vector<char> v((len + page - 1) / page);
#endif
    const bool ok = mincore(map, len, v.data()) == 0;
    munmap(map, len);
    if (!ok) return -1;
    size_t in = 0;
    for (const auto c : v) in += size_t(c & 1);
    return double(in) / double(v.size());
#else
    Q_UNUSED(path)
    return -1;
#endif
}

} // namespace mx::background

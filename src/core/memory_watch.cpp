// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/memory_watch.h"
#include "mx/disk_writer.h"

#include "core/log.h"
#include "mx/child_process.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QLocale>
#include <QtCore/QSet>

#include <algorithm>

#if defined(Q_OS_WIN)
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#elif defined(Q_OS_MACOS)
#include <climits>
#include <cstring>
#include <libproc.h>
#include <mach/mach.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <unistd.h>
#elif defined(Q_OS_LINUX)
#include <cerrno>
#include <cstring>
#include <malloc.h>
#include <sys/resource.h>
#endif

namespace mx {

QString memText(qint64 b)
{
    if (b < 0) return QStringLiteral("?");
    if (b >= (qint64(1) << 30)) return QStringLiteral("%1 GB").arg(double(b) / double(qint64(1) << 30), 0, 'f', 1);
    if (b >= (1 << 20)) return QStringLiteral("%1 MB").arg(b >> 20);
    return QStringLiteral("%1 KB").arg((b + 1023) >> 10);
}

static QString num(qint64 n)
{
    return QLocale::c().toString(n);
}

static QString known(int n)   // -1: this system does not tell
{
    return n < 0 ? QStringLiteral("?") : QString::number(n);
}

#if defined(Q_OS_LINUX)
static qint64 kbField(const QByteArray &text, const char *key)
{
    const int i = int(text.indexOf(key));
    if (i < 0) return -1;
    int j = i + int(qstrlen(key));
    while (j < text.size() && (text.at(j) == ' ' || text.at(j) == '\t')) ++j;
    int k = j;
    while (k < text.size() && text.at(k) >= '0' && text.at(k) <= '9') ++k;
    bool ok = false;
    const qint64 v = text.mid(j, k - j).toLongLong(&ok);
    return ok ? v * 1024 : -1;
}

static QByteArray readSmall(const QString &path, qint64 max = 4096)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.read(max) : QByteArray();
}

// [iss-11] #37 "some avg10=0.12 avg60=0.05 avg300=0.00 total=1\nfull avg10=..." -> "some 0.12/0.05, full ..."
static QString psiText(const QByteArray &t)
{
    QStringList parts;
    for (const QByteArray &l : t.split('\n')) {
        const QList<QByteArray> w = l.split(' ');
        if (w.size() < 3 || !w[1].startsWith("avg10=") || !w[2].startsWith("avg60=")) continue;
        parts << QStringLiteral("%1 %2/%3").arg(QString::fromLatin1(w[0]), QString::fromLatin1(w[1].mid(6)), QString::fromLatin1(w[2].mid(6)));
    }
    return parts.join(QStringLiteral(", "));
}

static qint64 cgroupValue(const QString &path)   // bytes; -1: "max" (no limit) or not there
{
    const QByteArray t = readSmall(path, 64).trimmed();
    bool ok = false;
    const qint64 v = t.toLongLong(&ok);
    return ok ? v : -1;
}
#endif

static int softFileLimit()
{
#if defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
    rlimit r = {};
    if (getrlimit(RLIMIT_NOFILE, &r) == 0 && r.rlim_cur != RLIM_INFINITY && r.rlim_cur < rlim_t(INT_MAX)) return int(r.rlim_cur);
#endif
    return -1;
}

// [iss-11] #37 most desktops start programs with 1024 open files allowed (the soft limit) and allow far more
// (the hard limit, 524288 under systemd): OctoMX takes what it may. Nothing here uses select(), so a
// descriptor over 1024 is fine.
QString ProcessMemory::raiseFileLimit()
{
#if defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
    rlimit r = {};
    if (getrlimit(RLIMIT_NOFILE, &r) != 0) return QStringLiteral("open file limit: not known");
    const rlim_t before = r.rlim_cur;
    // [iss-11] L-a no more than OctoMX can use: the connection limits of all networks together (eD2k at most
    // 2,000 plus 60, BitTorrent, Gnutella, Soulseek, the OctoMX network) and the open files stay far below
    // 65,536; the programs it starts get the limit it was started with back (mx/child_process.h)
    rlim_t want = r.rlim_max;
    if (want == RLIM_INFINITY || want > rlim_t(kMaxFileLimit)) want = rlim_t(kMaxFileLimit);
    if (before != RLIM_INFINITY) mx::child::setStartFileLimit(qint64(before));
#ifdef Q_OS_MACOS
    want = qMin<rlim_t>(want, rlim_t(OPEN_MAX));   // setrlimit refuses more
    int perProcess = 0;
    size_t len = sizeof perProcess;
    if (sysctlbyname("kern.maxfilesperproc", &perProcess, &len, nullptr, 0) == 0 && perProcess > 0) want = qMin<rlim_t>(want, rlim_t(perProcess));
#endif
    if (before != RLIM_INFINITY && want > before) {
        r.rlim_cur = want;
        if (setrlimit(RLIMIT_NOFILE, &r) == 0)
            return QStringLiteral("open file limit raised from %1 to %2").arg(QString::number(qulonglong(before)), QString::number(qulonglong(want)));
        return QStringLiteral("open file limit %1, could not be raised to %2: %3").arg(QString::number(qulonglong(before)), QString::number(qulonglong(want)), QString::fromLocal8Bit(strerror(errno)));
    }
    return QStringLiteral("open file limit %1 (enough, or the most allowed)").arg(before == RLIM_INFINITY ? QStringLiteral("none") : QString::number(qulonglong(before)));
#else
    return QString();   // Windows: no such limit (handles run into the millions)
#endif
}

int ProcessMemory::limitAllocatorArenas()
{
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
    if (qEnvironmentVariableIsSet("MALLOC_ARENA_MAX") || qgetenv("GLIBC_TUNABLES").contains("arena_max")) return 0;
    return mallopt(M_ARENA_MAX, kMallocArenas) == 1 ? kMallocArenas : 0;
#else
    return 0;
#endif
}

ProcessMemory ProcessMemory::now()
{
    ProcessMemory m;
#if defined(Q_OS_LINUX)
    QFile st(QStringLiteral("/proc/self/status"));
    if (st.open(QIODevice::ReadOnly)) {
        const QByteArray t = st.readAll();
        m.inUse = kbField(t, "VmRSS:");
        m.peak = kbField(t, "VmHWM:");
        const qint64 th = kbField(t, "Threads:");
        if (th >= 0) m.threads = int(th / 1024);
    }
    QFile mi(QStringLiteral("/proc/meminfo"));
    if (mi.open(QIODevice::ReadOnly)) {
        const QByteArray t = mi.read(4096);
        m.machineTotal = kbField(t, "MemTotal:");
        m.machineFree = kbField(t, "MemAvailable:");
        m.swapTotal = kbField(t, "SwapTotal:");
        m.swapFree = kbField(t, "SwapFree:");
    }
    m.openFiles = int(QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot).size());
    if (m.openFiles > 0) --m.openFiles;   // the listing itself
    // [iss-11] #37 what systemd-oomd looks at: memory pressure, of the system and of our cgroup (v2)
    m.pressure = psiText(readSmall(QStringLiteral("/proc/pressure/memory")));
    for (const QByteArray &l : readSmall(QStringLiteral("/proc/self/cgroup")).split('\n')) {
        if (!l.startsWith("0::/")) continue;
        const QString rel = QString::fromLocal8Bit(l.mid(3)).trimmed();
        const QString dir = QStringLiteral("/sys/fs/cgroup") + rel;
        if (rel.size() <= 1 || !QFile::exists(dir + QStringLiteral("/memory.current"))) break;
        m.cgroup = rel.section(QLatin1Char('/'), -1);
        m.cgroupCurrent = cgroupValue(dir + QStringLiteral("/memory.current"));
        m.cgroupMax = cgroupValue(dir + QStringLiteral("/memory.max"));
        m.cgroupHigh = cgroupValue(dir + QStringLiteral("/memory.high"));
        m.cgroupPressure = psiText(readSmall(dir + QStringLiteral("/memory.pressure")));
        break;
    }
    // the programs it started (the I2P router): the children of every thread
    QSet<int> kids;
    const QStringList tasks = QDir(QStringLiteral("/proc/self/task")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &t : tasks)
        for (const QByteArray &p : readSmall(QStringLiteral("/proc/self/task/%1/children").arg(t)).split(' '))
            if (const int pid = p.trimmed().toInt(); pid > 0) kids.insert(pid);
    for (const int pid : std::as_const(kids)) {
        ChildProcess c;
        c.name = QString::fromLocal8Bit(readSmall(QStringLiteral("/proc/%1/comm").arg(pid), 64).trimmed());
        c.inUse = kbField(readSmall(QStringLiteral("/proc/%1/status").arg(pid), 8192), "VmRSS:");
        if (!c.name.isEmpty()) m.children << c;
    }
#elif defined(Q_OS_WIN)
    PROCESS_MEMORY_COUNTERS_EX pmc = {};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc), sizeof(pmc))) {
        m.inUse = qint64(pmc.WorkingSetSize);
        m.peak = qint64(pmc.PeakWorkingSetSize);
        m.privateBytes = qint64(pmc.PrivateUsage);   // [iss-11] L3
    }
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        m.machineTotal = qint64(ms.ullTotalPhys);
        m.machineFree = qint64(ms.ullAvailPhys);
    }
    DWORD handles = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &handles) && handles > 0) m.openFiles = int(handles);
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te;
        te.dwSize = sizeof(te);
        int n = 0;
        const DWORD me = GetCurrentProcessId();
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == me) ++n;
        CloseHandle(snap);
        if (n > 0) m.threads = n;
    }
    // [iss-11] #37 the programs it started (the I2P router)
    const HANDLE procs = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (procs != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        const DWORD me = GetCurrentProcessId();
        for (BOOL ok = Process32FirstW(procs, &pe); ok; ok = Process32NextW(procs, &pe)) {
            if (pe.th32ParentProcessID != me || pe.th32ProcessID == me) continue;
            ChildProcess c;
            c.name = QString::fromWCharArray(pe.szExeFile);
            if (const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pe.th32ProcessID)) {
                PROCESS_MEMORY_COUNTERS cm;
                if (GetProcessMemoryInfo(h, &cm, sizeof(cm))) c.inUse = qint64(cm.WorkingSetSize);
                CloseHandle(h);
            }
            m.children << c;
        }
        CloseHandle(procs);
    }
#elif defined(Q_OS_MACOS)
    proc_taskinfo ti;
    if (proc_pidinfo(getpid(), PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) == int(sizeof(ti))) {
        m.inUse = qint64(ti.pti_resident_size);
        m.threads = int(ti.pti_threadnum);
    }
    rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) == 0) m.peak = qint64(ru.ru_maxrss);   // bytes on macOS
    quint64 total = 0;
    size_t len = sizeof(total);
    if (sysctlbyname("hw.memsize", &total, &len, nullptr, 0) == 0) m.machineTotal = qint64(total);
    vm_statistics64_data_t vs;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vs), &count) == KERN_SUCCESS)
        m.machineFree = qint64(vs.free_count + vs.inactive_count) * qint64(sysconf(_SC_PAGESIZE));
    const int bytes = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, nullptr, 0);
    if (bytes > 0) m.openFiles = bytes / int(sizeof(proc_fdinfo));
    // [iss-11] #37 the programs it started (the I2P router)
    pid_t kids[64];
    const int kb = proc_listpids(PROC_PPID_ONLY, uint32_t(getpid()), kids, int(sizeof kids));
    for (int i = 0; kb > 0 && i < kb / int(sizeof(pid_t)); ++i) {
        if (kids[i] <= 0) continue;
        ChildProcess c;
        char name[256] = {};
        if (proc_name(kids[i], name, sizeof name) > 0) c.name = QString::fromUtf8(name);
        proc_taskinfo ki;
        if (proc_pidinfo(kids[i], PROC_PIDTASKINFO, 0, &ki, sizeof(ki)) == int(sizeof(ki))) c.inUse = qint64(ki.pti_resident_size);
        m.children << c;
    }
#endif
    m.fileLimit = softFileLimit();
    return m;
}

static MemoryWatch *s_watch = nullptr;

void MemoryWatch::note(const QString &what)
{
    if (s_watch) s_watch->noteWork(what);
}

MemoryWatch::MemoryWatch(const QString &profileDir, QObject *parent) : QObject(parent), m_profile(profileDir)
{
    s_watch = this;
    m_clock.start();
    m_since = QDateTime::currentDateTime();
    connect(&m_lineTimer, &QTimer::timeout, this, [this] { line(); });
    connect(&m_recordTimer, &QTimer::timeout, this, [this] { check(); });
}

MemoryWatch::~MemoryWatch()
{
    if (s_watch == this) s_watch = nullptr;
}

QString MemoryWatch::recordPath(const QString &profileDir)
{
    return profileDir.isEmpty() ? QString() : QDir(profileDir).filePath(QStringLiteral("octomx.state"));
}

QString MemoryWatch::readRecord(const QString &profileDir)
{
    const QString path = recordPath(profileDir);
    if (path.isEmpty()) return QString();
    QByteArray asked;   // [freeze-611] a record of this process that the writer has not written yet
    if (diskwriter::pending(path, &asked)) return QString::fromUtf8(asked.left(16 * 1024));
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.read(16 * 1024));
}

void MemoryWatch::start(int lineEveryMs, int recordEveryMs)
{
    m_lineTimer.start(lineEveryMs);
    m_recordTimer.start(recordEveryMs);
    m_nextHourMs = m_clock.elapsed() + 3600 * 1000;
    line();
}

void MemoryWatch::stop()
{
    m_lineTimer.stop();
    m_recordTimer.stop();
}

QList<MemoryUse> MemoryWatch::collect() const
{
    QList<MemoryUse> all;
    for (const Source &s : m_sources)
        for (const MemoryUse &u : s())
            if (u.count > 0 || u.bytes > 0) all << u;
    std::stable_sort(all.begin(), all.end(), [](const MemoryUse &a, const MemoryUse &b) { return a.bytes > b.bytes; });
    return all;
}

static QString usesText(const QList<MemoryUse> &uses, int most)
{
    QStringList parts;
    for (const MemoryUse &u : uses) {
        if (parts.size() >= most) break;
        parts << (u.bytes > 0 ? QStringLiteral("%1 %2 (%3)").arg(u.what, num(u.count), memText(u.bytes))
                              : QStringLiteral("%1 %2").arg(u.what, num(u.count)));
    }
    return parts.join(QStringLiteral(", "));
}

// [iss-11] #37 L3 the numbers of the line and the state file that not every system has
static QString processText(const ProcessMemory &m)
{
#ifdef Q_OS_WIN
    QString t = QStringLiteral("%1 in use (working set, peak %2), private %3").arg(memText(m.inUse), memText(m.peak), memText(m.privateBytes));
#else
    QString t = QStringLiteral("%1 in use (peak %2)").arg(memText(m.inUse), memText(m.peak));
#endif
    t += QStringLiteral(", the computer has %1 free of %2").arg(memText(m.machineFree), memText(m.machineTotal));
    if (m.swapTotal > 0) t += QStringLiteral(", swap %1 free of %2").arg(memText(m.swapFree), memText(m.swapTotal));
#ifdef Q_OS_WIN
    t += QStringLiteral(", %1 handles, %2 threads").arg(known(m.openFiles), known(m.threads));
#else
    t += QStringLiteral(", %1 open files (limit %2), %3 threads").arg(known(m.openFiles), m.fileLimit < 0 ? QStringLiteral("none") : known(m.fileLimit), known(m.threads));
#endif
    return t;
}

static QString pressureText(const ProcessMemory &m)
{
    QStringList parts;
    if (!m.pressure.isEmpty()) parts << QStringLiteral("memory pressure %1").arg(m.pressure);
    if (!m.cgroup.isEmpty()) {
        QString c = QStringLiteral("cgroup %1 %2").arg(m.cgroup, memText(m.cgroupCurrent));
        if (m.cgroupHigh >= 0) c += QStringLiteral(" (high %1)").arg(memText(m.cgroupHigh));
        if (m.cgroupMax >= 0) c += QStringLiteral(" (max %1)").arg(memText(m.cgroupMax));
        if (!m.cgroupPressure.isEmpty()) c += QStringLiteral(", pressure %1").arg(m.cgroupPressure);
        parts << c;
    }
    QStringList kids;
    for (const ChildProcess &c : m.children) kids << QStringLiteral("%1 %2").arg(c.name, memText(c.inUse));
    if (!kids.isEmpty()) parts << QStringLiteral("programs it started: %1").arg(kids.join(QStringLiteral(", ")));
    return parts.join(QStringLiteral("; "));
}

QString MemoryWatch::line()
{
    const ProcessMemory m = ProcessMemory::now();
    const QList<MemoryUse> uses = collect();
    QString text = QStringLiteral("memory: %1").arg(processText(m));
    const QString more = pressureText(m);
    if (!more.isEmpty()) text += QStringLiteral("; ") + more;
    if (!uses.isEmpty()) text += QStringLiteral("; largest: ") + usesText(uses, 10);
    qCInfo(lcCore).noquote() << text;
    m_lines << QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss ")) + text;
    while (m_lines.size() > 4) m_lines.removeFirst();
    m_lastLineInUse = m.inUse;
    judge(m, uses);
    relieve(m);
    warnFiles(m);
    writeRecord(QStringLiteral("memory line"));
    return text;
}

void MemoryWatch::check()
{
    const ProcessMemory m = ProcessMemory::now();
    // grown by a clear step since the last line: a line now, not in five minutes
    const qint64 step = qMax(m_step, m_lastLineInUse / 4);
    if (m.inUse > 0 && m.inUse - m_lastLineInUse >= step) {
        line();
        return;
    }
    relieve(m);
    warnFiles(m);
    writeRecord(QStringLiteral("every minute"));
}

// [iss-11] #37 at the limit no connection and no file can be opened (and the listeners pause): said in time
void MemoryWatch::warnFiles(const ProcessMemory &m)
{
    if (m.fileLimit <= 0 || m.openFiles < 0 || m.openFiles < m.fileLimit * 85 / 100) return;
    const qint64 now = m_clock.elapsed();
    if (m_lastFileWarnMs >= 0 && now - m_lastFileWarnMs < 600000) return;
    m_lastFileWarnMs = now;
    qCWarning(lcCore).noquote() << QStringLiteral("open files: %1 of the limit %2; at the limit no connection or file can be opened "
                                                  "(the limit: ulimit -n, or LimitNOFILE= for a service)").arg(QString::number(m.openFiles), QString::number(m.fileLimit));
}

void MemoryWatch::relieve(const ProcessMemory &m)
{
    if (m.machineTotal <= 0 || m.machineFree < 0 || m.machineFree >= m.machineTotal / 10) return;
    const qint64 now = m_clock.elapsed();
    if (m_lastReliefMs >= 0 && now - m_lastReliefMs < 600000) return;
    m_lastReliefMs = now;
    for (const auto &f : std::as_const(m_reliefs)) f();
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
    malloc_trim(0);
#endif
    const ProcessMemory after = ProcessMemory::now();
    qCWarning(lcCore).noquote() << QStringLiteral("memory: the computer has only %1 free of %2; caches given back, OctoMX uses %3 (was %4)")
                                       .arg(memText(m.machineFree), memText(m.machineTotal), memText(after.inUse), memText(m.inUse));
}

void MemoryWatch::judge(const ProcessMemory &m, const QList<MemoryUse> &uses)
{
    const qint64 now = m_clock.elapsed();
    if (now >= m_nextHourMs) {
        m_nextHourMs = now + 3600 * 1000;
        Hour h;
        h.inUse = m.inUse;
        for (const MemoryUse &u : uses) h.bytes.insert(u.what, u.bytes);
        m_hours << h;
        while (m_hours.size() > 7) m_hours.removeFirst();
    }
    const bool canWarn = m_lastWarnMs < 0 || now - m_lastWarnMs >= 3600 * 1000;
    if (!canWarn || m.inUse <= 0) return;
    QString why;
    if (m.machineTotal > 0 && m.inUse > m.machineTotal / 2)
        why = QStringLiteral("OctoMX uses more than half of the computer's memory");
    else if (m_hours.size() >= 7) {
        bool rising = true;
        for (int i = 1; i < m_hours.size(); ++i) rising = rising && m_hours[i].inUse > m_hours[i - 1].inUse;
        const qint64 grew = m_hours.last().inUse - m_hours.first().inUse;
        if (rising && grew > 200LL * 1024 * 1024 && grew > m_hours.first().inUse * 3 / 10)
            why = QStringLiteral("OctoMX grew in each of the last 6 hours, by %1").arg(memText(grew));
    }
    if (why.isEmpty()) return;
    m_lastWarnMs = now;
    // what grew most since the first hourly sample
    QList<QPair<qint64, QString>> growth;
    if (!m_hours.isEmpty())
        for (const MemoryUse &u : uses) {
            const qint64 g = u.bytes - m_hours.first().bytes.value(u.what, 0);
            if (g > 0) growth << qMakePair(g, u.what);
        }
    std::sort(growth.begin(), growth.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    QStringList grewMost;
    for (int i = 0; i < growth.size() && i < 4; ++i) grewMost << QStringLiteral("%1 (+%2)").arg(growth[i].second, memText(growth[i].first));
    qCWarning(lcCore).noquote() << QStringLiteral("memory: %1 (%2 in use, %3 free of %4); largest: %5%6")
                                       .arg(why, memText(m.inUse), memText(m.machineFree), memText(m.machineTotal), usesText(uses, 6),
                                            grewMost.isEmpty() ? QString() : QStringLiteral("; grew most: ") + grewMost.join(QStringLiteral(", ")));
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
    // memory freed inside the program goes back to the system (cheap; glibc keeps it otherwise)
    malloc_trim(0);
#endif
}

void MemoryWatch::noteWork(const QString &what)
{
    m_lastWork = what;
    const qint64 now = m_clock.elapsed();
    if (m_lastWorkRecordMs && now - m_lastWorkRecordMs < 10000) return;
    m_lastWorkRecordMs = now;
    writeRecord(what);
}

void MemoryWatch::writeRecord(const QString &reason)
{
    const QString path = recordPath(m_profile);
    if (path.isEmpty()) return;
    const ProcessMemory m = ProcessMemory::now();
    QString t;
    t += QStringLiteral("written: %1 (%2)\n").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")), reason);
    t += QStringLiteral("running since: %1\n").arg(m_since.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    t += QStringLiteral("memory: %1\n").arg(processText(m));
    const QString more = pressureText(m);
    if (!more.isEmpty()) t += QStringLiteral("system: %1\n").arg(more);
    const QString work = m_work ? m_work() : QString();
    if (!work.isEmpty()) t += QStringLiteral("running: %1\n").arg(work);
    if (!m_lastWork.isEmpty()) t += QStringLiteral("last heavy work started: %1\n").arg(m_lastWork);
    for (const QString &l : std::as_const(m_lines)) t += QStringLiteral("log: %1\n").arg(l.left(600));
    // [iss-11] L1 written beside and put in place: a stop while writing leaves the last whole record
    // [freeze-611] by the writer's thread (mx/disk_writer.h): every minute the main thread waited for its sync
    diskwriter::replace(path, t.toUtf8());
}

} // namespace mx

// SPDX-License-Identifier: GPL-3.0-or-later
// [search-1] a sampling profiler of the main thread for tst_search_load (Linux; perf is not allowed for users here):
// SIGPROF every millisecond of the process's processor time, the handler keeps the call stack when it interrupted the
// main thread; at the end the functions with the most samples, inclusive (on the stack) and self (at the top).
#pragma once

#if defined(__linux__)
#include <QtCore/QHash>
#include <QtCore/QProcess>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include <atomic>
#include <cxxabi.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <link.h>
#include <signal.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

namespace searchprof {

constexpr int kDepth = 48;
constexpr int kMaxSamples = 200000;
struct Sample { int n; void *pc[kDepth]; };
inline std::vector<Sample> &samples() { static std::vector<Sample> s; return s; }
inline std::atomic<int> &used() { static std::atomic<int> u{0}; return u; }
inline pid_t &mainTid() { static pid_t t = 0; return t; }
inline std::atomic<bool> &on() { static std::atomic<bool> o{false}; return o; }

inline void handler(int)
{
    if (!on().load(std::memory_order_relaxed) || pid_t(syscall(SYS_gettid)) != mainTid()) return;
    const int i = used().fetch_add(1);
    if (i >= kMaxSamples) return;
    Sample &s = samples()[size_t(i)];
    s.n = backtrace(s.pc, kDepth);
}

inline void start()
{
    samples().resize(kMaxSamples);
    used() = 0;
    mainTid() = pid_t(syscall(SYS_gettid));
    void *warm[4];
    backtrace(warm, 4);   // loads the unwinder before the first signal
    struct sigaction sa {};
    sa.sa_handler = handler;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGPROF, &sa, nullptr);
    on() = true;
    itimerval t{{0, 1000}, {0, 1000}};
    setitimer(ITIMER_PROF, &t, nullptr);
}

// the name of a code address: an exported symbol of a library, else addr2line on the program
inline QString nameOf(void *pc, QHash<void *, QString> &cache, QHash<QString, QList<void *>> &pending)
{
    auto it = cache.constFind(pc);
    if (it != cache.constEnd()) return *it;
    Dl_info info{};
    if (dladdr(pc, &info) && info.dli_sname) {
        int st = 0;
        char *d = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &st);
        const QString n = QString::fromLatin1(st == 0 && d ? d : info.dli_sname);
        free(d);
        cache.insert(pc, n);
        return n;
    }
    pending[QString::fromLocal8Bit(info.dli_fname ? info.dli_fname : "?")] << pc;
    return QString();
}

inline QString shortName(QString n)
{
    // drop argument lists, keep the function: "mx::SearchMerger::relinkAll(QStringList*)" -> "mx::SearchMerger::relinkAll"
    int depth = 0;
    for (int i = 0; i < n.size(); ++i) {
        if (n[i] == QLatin1Char('<')) ++depth;
        else if (n[i] == QLatin1Char('>')) --depth;
        else if (n[i] == QLatin1Char('(') && depth == 0 && i > 0) return n.left(i);
    }
    return n;
}

// stops sampling and prints the top functions
inline void stopAndReport(int top = 40)
{
    itimerval t{};
    setitimer(ITIMER_PROF, &t, nullptr);
    on() = false;
    const int n = std::min(used().load(), kMaxSamples);
    QHash<void *, QString> cache;
    QHash<QString, QList<void *>> pending;
    for (int i = 0; i < n; ++i)
        for (int k = 0; k < samples()[size_t(i)].n; ++k) nameOf(samples()[size_t(i)].pc[k], cache, pending);
    // the program's own functions: addr2line with the module's offsets
    for (auto it = pending.constBegin(); it != pending.constEnd(); ++it) {
        QList<void *> pcs = it.value();
        std::sort(pcs.begin(), pcs.end());
        pcs.erase(std::unique(pcs.begin(), pcs.end()), pcs.end());
        Dl_info info{};
        dladdr(pcs.first(), &info);
        const quintptr base = quintptr(info.dli_fbase);
        QStringList args{QStringLiteral("-f"), QStringLiteral("-C"), QStringLiteral("-e"), it.key()};
        for (void *pc : pcs) args << QStringLiteral("0x%1").arg(quintptr(pc) - base - 1, 0, 16);
        QProcess p;
        p.start(QStringLiteral("addr2line"), args);
        p.waitForFinished(120000);
        const QStringList lines = QString::fromLocal8Bit(p.readAllStandardOutput()).split(QLatin1Char('\n'));
        for (int i = 0; i < pcs.size(); ++i) cache.insert(pcs[i], lines.value(2 * i));
    }
    QHash<QString, int> incl, self;
    for (int i = 0; i < n; ++i) {
        const Sample &s = samples()[size_t(i)];
        QSet<QString> seen;
        // frame 0 is the handler, 1 the signal trampoline
        for (int k = 2; k < s.n; ++k) {
            const QString f = shortName(cache.value(s.pc[k]));
            if (k == 2) ++self[f];
            if (!seen.contains(f)) { seen.insert(f); ++incl[f]; }
        }
    }
    auto print = [&](const QHash<QString, int> &h, const char *what) {
        QList<QPair<int, QString>> v;
        for (auto it = h.constBegin(); it != h.constEnd(); ++it) v << qMakePair(it.value(), it.key());
        std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        qInfo("profile (%s), %d samples of 1 ms:", what, n);
        for (int i = 0; i < v.size() && i < top; ++i)
            qInfo("  %5.1f %%  %6d  %s", 100.0 * v[i].first / qMax(1, n), v[i].first, qPrintable(v[i].second.left(160)));
    };
    print(incl, "inclusive");
    print(self, "self");
}

} // namespace searchprof
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
// [crash-1] A program that really crashes: crash_victim <folder> <how>. tst_crash starts it and reads
// the crash file. Before it crashes it writes <folder>/where.txt: the place of the crashing function as
// the crash file should show it, and whether the session before left a crash file.
#include <QtCore/QCoreApplication>
#include <QtCore/QFile>

#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <thread>

#include "mx/crash_handler.h"

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <csignal>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/resource.h>
#endif

#define NOINLINE __attribute__((noinline))

using Function = int (*)(int);
static volatile int g_sink = 0;
static Function volatile g_bad = nullptr;
static int *volatile g_null = nullptr;

NOINLINE int crashNull(int n) { g_sink = g_sink + 1; *g_null = n; return g_sink + n; }
NOINLINE int crashCall(int n) { g_sink = g_sink + 1; return g_bad(n) + g_sink; }
NOINLINE int crashAbort(int n) { g_sink = g_sink + n; abort(); return g_sink; }
NOINLINE int crashThrow(int n)
{
    g_sink = g_sink + n;
    throw std::runtime_error("a text with personal data");
}
NOINLINE int crashFatal(int n) { g_sink = g_sink + n; qFatal("a text with personal data"); return g_sink; }
NOINLINE int crashOverflow(int n)
{
    if (n < g_sink) return n;                        // never: g_sink is 0
    volatile char room[512];
    room[n & 511] = char(n);
    return crashOverflow(n + 1) + room[(n + 1) & 511];
}

static unsigned long long offsetOf(Function f)
{
    const auto a = reinterpret_cast<uintptr_t>(f);
#ifdef Q_OS_WIN
    return a - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
#else
    Dl_info info = {};
    dladdr(reinterpret_cast<void *>(a), &info);
    return a - reinterpret_cast<uintptr_t>(info.dli_fbase);
#endif
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 3) return 2;
#ifdef Q_OS_WIN
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#else
    const rlimit noCore = {1, 1};                     // 1: no core dump, also not to a program (apport)
    setrlimit(RLIMIT_CORE, &noCore);
#endif
    const QString dir = QString::fromLocal8Bit(argv[1]);
    const QByteArray how(argv[2]);
    const bool ok = mx::crash::install(dir);
    // as the program's log does
    qInstallMessageHandler([](QtMsgType t, const QMessageLogContext &, const QString &) { if (t == QtFatalMsg) mx::crash::noteQtFatal(); });
    const Function f = how == "call" ? crashCall : how == "abort" ? crashAbort : how == "throw" ? crashThrow : how == "fatal" ? crashFatal
        : how == "overflow" || how == "thread-overflow" ? crashOverflow : crashNull;
    QFile where(dir + QStringLiteral("/where.txt"));
    if (!where.open(QIODevice::WriteOnly | QIODevice::Truncate)) return 2;
    where.write(QByteArray::number(qulonglong(offsetOf(f)), 16) + ' ' + (ok ? "installed" : "failed") + ' '
                + (mx::crash::previousSessionCrashed() ? "crashed-before" : "fine-before") + '\n');
    where.close();
    if (how == "none") return 0;
#ifndef Q_OS_WIN
    if (how == "sent") { raise(SIGSEGV); return 0; }
#endif
    if (how == "thread") {
        std::thread t([] { crashNull(1); });
        t.join();
    } else if (how == "thread-overflow") {            // [iss-11] #37 every thread has a stack for the handler
        std::thread t([] { g_sink = crashOverflow(1); });
        t.join();
#ifndef Q_OS_WIN
    } else if (how == "no-files") {                   // [iss-11] #37 every descriptor in use, then a crash
        const rlimit few = {64, 64};
        setrlimit(RLIMIT_NOFILE, &few);
        while (::open("/dev/null", O_RDONLY) >= 0) {}
        g_sink = crashNull(1);
#endif
    } else if (how == "both") {                       // several threads crash at the same time
        std::thread t[4];
        for (std::thread &x : t) x = std::thread([] { crashNull(1); });
        for (std::thread &x : t) x.join();
    } else {
        g_sink = f(1);
    }
    return 0;
}

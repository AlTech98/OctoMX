// SPDX-License-Identifier: GPL-3.0-or-later
// [crash-1] see mx/crash_handler.h
#include "mx/crash_handler.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>
#include <QtCore/QSysInfo>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cxxabi.h>
#include <exception>
#include <new>
#include <typeinfo>

#ifdef Q_OS_WIN
#include <windows.h>
#include <csignal>
#else
#include <cerrno>
#include <csetjmp>
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#include <link.h>
#include <sys/prctl.h>
#include <ucontext.h>
#include <unwind.h>
#endif
#ifdef Q_OS_LINUX
#include <dlfcn.h>
#endif
#ifdef Q_OS_MACOS
#include <dlfcn.h>
#include <pthread/introspection.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <sys/ucontext.h>
#endif

namespace mx::crash {

namespace {

constexpr const char *kProgram = "octomx";          // the module name of the program itself
constexpr int kMaxFrames = 64;
[[maybe_unused]] constexpr unsigned kMaxSeconds = 10; // a report that takes longer is given up

// ---- prepared by install(), only read afterwards
char g_header[1024];                                // version, build and system lines
size_t g_headerSize = 0;
bool g_installed = false;
bool g_previous = false;
std::terminate_handler g_prevTerminate = nullptr;
std::atomic<const char *> g_exceptionType{nullptr}; // a string of the program's own type information

// ---- output: one buffer and the system's write call
char g_out[1024];
size_t g_outSize = 0;

#ifdef Q_OS_WIN
HANDLE g_file = INVALID_HANDLE_VALUE;
#else
int g_file = -1;
#endif

void flushOut()
{
    size_t done = 0;
    while (done < g_outSize) {
#ifdef Q_OS_WIN
        DWORD n = 0;
        if (!WriteFile(g_file, g_out + done, DWORD(g_outSize - done), &n, nullptr) || n == 0) break;
#else
        const ssize_t n = ::write(g_file, g_out + done, g_outSize - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
#endif
        done += size_t(n);
    }
    g_outSize = 0;
}

void put(const char *s, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (g_outSize == sizeof g_out) flushOut();
        g_out[g_outSize++] = s[i];
    }
}
void put(const char *s) { put(s, strlen(s)); }

void putNumber(uint64_t v, unsigned base = 10, unsigned width = 1)
{
    char b[24];
    unsigned n = 0;
    do {
        b[n++] = "0123456789abcdef"[v % base];
        v /= base;
    } while (v && n < sizeof b);
    while (n < width && n < sizeof b) b[n++] = '0';
    while (n) put(&b[--n], 1);
}
void putHex(uint64_t v) { put("0x"); putNumber(v, 16); }

// names of modules, threads and types: letters that cannot end a line or look like a path
void putName(const char *s, size_t max = 100)
{
    for (size_t i = 0; s[i] && i < max; ++i) {
        const char c = s[i];
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || c == '.' || c == '_' || c == '-' || c == '+' || c == '[' || c == ']';
        put(ok ? &s[i] : "_", 1);
    }
}

// "2026-12-04 13:22:11 UTC (1796390531)" without the C library's time functions
void putTime(int64_t t)
{
    const int64_t days = t / 86400, secs = t % 86400;
    const int64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int64_t month = mp < 10 ? mp + 3 : mp - 9;
    putNumber(uint64_t(yoe + era * 400 + (month <= 2 ? 1 : 0)), 10, 4);
    put("-"); putNumber(uint64_t(month), 10, 2);
    put("-"); putNumber(uint64_t(doy - (153 * mp + 2) / 5 + 1), 10, 2);
    put(" "); putNumber(uint64_t(secs / 3600), 10, 2);
    put(":"); putNumber(uint64_t(secs / 60 % 60), 10, 2);
    put(":"); putNumber(uint64_t(secs % 60), 10, 2);
    put(" UTC ("); putNumber(uint64_t(t)); put(")\n");
}

// an address is only told when it is a small number (a null pointer and an offset): anything else
// is either meaningless or may be data that was taken for a pointer
void putFaultAddress(uint64_t a)
{
    if (a < 0x10000) { put(", address "); putHex(a); }
}

void putStart(int64_t now, uint64_t uptimeSeconds)
{
    put(g_header, g_headerSize);
    put("time: "); putTime(now);
    put("uptime: "); putNumber(uptimeSeconds); put(" s\n");
}

void putException()
{
    if (const char *t = g_exceptionType.load()) { put("exception type: "); putName(t); put("\n"); }
}

void putFrame(int index, const char *module, uint64_t offset, bool guess)
{
    if (index < 10) put(" ");
    putNumber(uint64_t(index));
    put(guess ? "~ " : "  ");
    if (module) { putName(module, 60); put(" +"); putHex(offset); } else { put("unknown"); }
    put("\n");
}

void onTerminate()
{
    if (const std::type_info *t = abi::__cxa_current_exception_type()) g_exceptionType = t->name();
    if (g_prevTerminate) g_prevTerminate();
    abort();
}

#ifndef Q_OS_WIN
// =========================================================================== Linux, macOS

constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP, SIGSYS};
constexpr int kSignalCount = int(sizeof kSignals / sizeof *kSignals);
struct sigaction g_old[kSignalCount];

char g_path[4096];
// [iss-11] #37, L-b the crash file and the module list are open from the start: a program that ran out of
// descriptors (EMFILE), with other threads taking every one that comes free, still writes its report.
// The empty crash file is removed when the program ends normally (atexit); one left by a kill is empty
// and removed at the next start.
#ifdef Q_OS_LINUX
int g_mapsFd = -1;                                   // /proc/self/maps, read again from the start
#endif
std::atomic<bool> g_threadStacks{false};             // [iss-11] #37 every new thread gets a signal stack
pid_t g_pid = 0;
pthread_t g_mainThread;
time_t g_started = 0;                                // monotonic clock

std::atomic<uintptr_t> g_owner{0};                   // the thread that writes the report
std::atomic<bool> g_finished{false};
int g_signal = 0;
uintptr_t g_pc = 0, g_sp = 0;
[[maybe_unused]] uintptr_t g_fp = 0, g_lr = 0;
sigjmp_buf g_jump;
volatile sig_atomic_t g_canJump = 0;

// --- the modules of the process: name, where its code is, what its addresses are relative to
struct Module {
    uintptr_t start, end, base;
    char name[56];
};
#ifdef Q_OS_MACOS
constexpr int kMaxModules = 2048;                    // kept up to date by dyld (onImage)
#else
constexpr int kMaxModules = 512;                     // read from /proc/self/maps when needed
#endif
Module g_modules[kMaxModules];
std::atomic<int> g_moduleCount{0};

const Module *findModule(uintptr_t a)
{
    const int n = g_moduleCount.load();
    for (int i = 0; i < n; ++i)
        if (a >= g_modules[i].start && a < g_modules[i].end) return &g_modules[i];
    return nullptr;
}

int g_frameIndex = 0;
void writeFrame(uintptr_t a, bool guess = false)
{
    const Module *m = findModule(a);
    putFrame(g_frameIndex++, m ? m->name : nullptr, m ? a - m->base : 0, guess);
    flushOut();                                      // a later crash in the handler loses nothing
}

#ifdef Q_OS_LINUX
uintptr_t g_exeBase = 0;
constexpr int kMaxScan = 32;                        // code addresses taken from the stack memory
uintptr_t g_stackEnd = 0;                            // the end of the memory area the stack pointer is in

// /proc/self/maps, character by character: "start-end perms offset dev inode   path"
void loadModules()
{
    const int fd = g_mapsFd;
    if (fd < 0 || lseek(fd, 0, SEEK_SET) != 0) return;   // a proc file read from 0 again is made again
    static char buf[4096];
    uintptr_t start = 0, end = 0, offset = 0, base = 0;
    uint64_t inode = 0, baseInode = 0;
    char perms[4] = {0, 0, 0, 0};
    char name[56];
    unsigned nameLen = 0, permLen = 0;
    int field = 0;                                   // 0 start, 1 end, 2 perms, 3 offset, 4 dev, 5 inode, 6 blanks, 7 path
    auto hex = [](uintptr_t v, char c) {
        return (v << 4) | uintptr_t(c >= 'a' ? c - 'a' + 10 : c - '0');
    };
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (ssize_t i = 0; i < n; ++i) {
            const char c = buf[i];
            if (c == '\n') {
                name[nameLen] = 0;
                if (g_sp >= start && g_sp < end) g_stackEnd = end;
                if (offset == 0) { base = start; baseInode = inode; }
                const int k = g_moduleCount.load();
                if (perms[2] == 'x' && nameLen && k < kMaxModules) {
                    Module &m = g_modules[k];
                    m.start = start;
                    m.end = end;
                    m.base = baseInode == inode ? base : start - offset;
                    memcpy(m.name, name, sizeof m.name);
                    // "octomx (deleted)": an update replaced the file meanwhile
                    if (char *d = strstr(m.name, " (deleted)")) *d = 0;
                    // the program itself, whatever its file is called
                    const auto own = reinterpret_cast<uintptr_t>(&loadModules);
                    if (own >= start && own < end) { strcpy(m.name, kProgram); m.base = g_exeBase; }
                    g_moduleCount = k + 1;
                }
                start = end = offset = 0;
                inode = 0;
                nameLen = permLen = 0;
                field = 0;
            } else if (field == 0) {
                if (c == '-') field = 1; else start = hex(start, c);
            } else if (field == 1) {
                if (c == ' ') field = 2; else end = hex(end, c);
            } else if (field == 2) {
                if (c == ' ') field = 3; else if (permLen < 4) perms[permLen++] = c;
            } else if (field == 3) {
                if (c == ' ') field = 4; else offset = hex(offset, c);
            } else if (field == 4) {
                if (c == ' ') field = 5;
            } else if (field == 5) {
                if (c == ' ') field = 6; else inode = inode * 10 + uint64_t(c - '0');
            } else {
                if (field == 6 && c == ' ') continue;
                field = 7;
                if (c == '/') nameLen = 0;           // the file name only, never the path
                else if (nameLen < sizeof name - 1) name[nameLen++] = c;
            }
        }
    }
}

bool g_seenFault = false;
int g_skipped = 0;
_Unwind_Reason_Code onFrame(_Unwind_Context *c, void *)
{
    int before = 0;
    const uintptr_t ip = _Unwind_GetIPInfo(c, &before);
    if (!g_seenFault) {                              // the handler's own frames
        if (ip != g_pc) return ++g_skipped > 32 ? _URC_END_OF_STACK : _URC_NO_REASON;
        g_seenFault = true;
        return _URC_NO_REASON;                       // written already
    }
    if (!ip) return _URC_END_OF_STACK;
    writeFrame(ip);
    return g_frameIndex >= kMaxFrames ? _URC_END_OF_STACK : _URC_NO_REASON;
}

void walkStack() { _Unwind_Backtrace(onFrame, nullptr); }

// The unwinder could not follow the stack (a call through a bad pointer, a damaged stack): every
// value on the stack that points behind a call instruction is told, marked as a guess
void scanStack()
{
    if (g_frameIndex > 2 || !g_stackEnd) return;
    const uintptr_t first = (g_sp + sizeof(uintptr_t) - 1) & ~(sizeof(uintptr_t) - 1);
    int found = 0;
    for (uintptr_t p = first; p + sizeof(uintptr_t) <= g_stackEnd && p < first + 64 * 1024 && found < kMaxScan; p += sizeof(uintptr_t)) {
        const uintptr_t a = *reinterpret_cast<const uintptr_t *>(p);
        const Module *m = findModule(a);
        if (!m || a - m->start < 8) continue;
#if defined(__x86_64__)
        const unsigned char *code = reinterpret_cast<const unsigned char *>(a);
        bool call = code[-5] == 0xE8;
        for (int k = 2; k <= 7 && !call; ++k) call = code[-k] == 0xFF && ((code[1 - k] >> 3) & 7) == 2;
        if (!call) continue;
#endif
        writeFrame(a, true);
        ++found;
    }
}

int onExecutable(dl_phdr_info *info, size_t, void *data)   // the first one is the program itself
{
    g_exeBase = info->dlpi_addr;
    auto *id = static_cast<QByteArray *>(data);
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) &ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE) continue;
        const char *p = reinterpret_cast<const char *>(info->dlpi_addr + ph.p_vaddr);
        const char *end = p + ph.p_memsz;
        while (p + sizeof(ElfW(Nhdr)) <= end) {
            const auto *n = reinterpret_cast<const ElfW(Nhdr) *>(p);
            const char *name = p + sizeof *n;
            const char *desc = name + ((n->n_namesz + 3) & ~3u);
            if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 && memcmp(name, "GNU", 4) == 0)
                *id = QByteArray(desc, int(n->n_descsz)).toHex();
            p = desc + ((n->n_descsz + 3) & ~3u);
        }
    }
    return 1;
}
#endif // Q_OS_LINUX

#ifdef Q_OS_MACOS
char g_uuid[40];

void onImage(const mach_header *mh, intptr_t)
{
    const int k = g_moduleCount.load();
    if (k >= kMaxModules) return;
    const auto *h = reinterpret_cast<const mach_header_64 *>(mh);
    Module &m = g_modules[k];
    m.start = m.base = reinterpret_cast<uintptr_t>(h);
    m.end = m.start;
    const char *p = reinterpret_cast<const char *>(h + 1);
    for (uint32_t i = 0; i < h->ncmds; ++i) {
        const auto *lc = reinterpret_cast<const load_command *>(p);
        if (lc->cmd == LC_SEGMENT_64) {
            const auto *s = reinterpret_cast<const segment_command_64 *>(p);
            if (strcmp(s->segname, SEG_TEXT) == 0) m.end = m.start + s->vmsize;
        } else if (lc->cmd == LC_UUID && h->filetype == MH_EXECUTE) {
            const auto *u = reinterpret_cast<const uuid_command *>(p);
            for (int b = 0; b < 16; ++b) {
                g_uuid[2 * b] = "0123456789abcdef"[u->uuid[b] >> 4];
                g_uuid[2 * b + 1] = "0123456789abcdef"[u->uuid[b] & 15];
            }
        }
        p += lc->cmdsize;
    }
    Dl_info info;
    const char *name = dladdr(mh, &info) && info.dli_fname ? info.dli_fname : "unknown";
    if (const char *s = strrchr(name, '/')) name = s + 1;
    if (h->filetype == MH_EXECUTE) name = kProgram;
    strlcpy(m.name, name, sizeof m.name);
    g_moduleCount = k + 1;
}

void loadModules() {}

// read through the kernel: a bad address is an error, not a crash
bool readWords(uintptr_t a, uintptr_t *out, unsigned words)
{
    vm_size_t got = 0;
    const vm_size_t want = words * sizeof(uintptr_t);
    return (a & 7) == 0 && vm_read_overwrite(mach_task_self(), vm_address_t(a), want,
                                             reinterpret_cast<vm_address_t>(out), &got) == KERN_SUCCESS && got == want;
}

// every function of a macOS program keeps the chain of frame pointers
void walkStack()
{
    auto plain = [](uintptr_t a) { return a & 0x00007FFFFFFFFFFFULL; };   // without the pointer signature (arm64)
    uintptr_t w[2] = {0, 0};
#if defined(__arm64__)
    if (findModule(plain(g_lr))) writeFrame(plain(g_lr));                  // the caller of a function without a frame
#else
    if (!findModule(g_pc) && readWords(g_sp, w, 1)) writeFrame(w[0]);      // a call through a bad pointer
#endif
    uintptr_t fp = g_fp;
    while (g_frameIndex < kMaxFrames && fp && readWords(fp, w, 2) && w[1]) {
        if (plain(w[1]) != plain(g_lr) || g_frameIndex > 2) writeFrame(plain(w[1]));
        if (w[0] <= fp) break;
        fp = w[0];
    }
}
void scanStack() {}
#endif // Q_OS_MACOS

void readContext(void *context)
{
    auto *uc = static_cast<ucontext_t *>(context);
#if defined(Q_OS_LINUX) && defined(__x86_64__)
    g_pc = uintptr_t(uc->uc_mcontext.gregs[REG_RIP]);
    g_sp = uintptr_t(uc->uc_mcontext.gregs[REG_RSP]);
#elif defined(Q_OS_LINUX) && defined(__aarch64__)
    g_pc = uintptr_t(uc->uc_mcontext.pc);
    g_sp = uintptr_t(uc->uc_mcontext.sp);
#elif defined(Q_OS_MACOS) && defined(__x86_64__)
    g_pc = uc->uc_mcontext->__ss.__rip;
    g_sp = uc->uc_mcontext->__ss.__rsp;
    g_fp = uc->uc_mcontext->__ss.__rbp;
#elif defined(Q_OS_MACOS) && defined(__arm64__)
    g_pc = uintptr_t(__darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss));
    g_sp = uintptr_t(__darwin_arm_thread_state64_get_sp(uc->uc_mcontext->__ss));
    g_fp = uintptr_t(__darwin_arm_thread_state64_get_fp(uc->uc_mcontext->__ss));
    g_lr = uintptr_t(__darwin_arm_thread_state64_get_lr(uc->uc_mcontext->__ss));
#else
    (void)uc;
#endif
}

const char *signalName(int s)
{
    switch (s) {
    case SIGSEGV: return "SIGSEGV (invalid memory access)";
    case SIGBUS: return "SIGBUS (invalid memory access)";
    case SIGILL: return "SIGILL (invalid instruction)";
    case SIGFPE: return "SIGFPE (arithmetic error)";
    case SIGABRT: return "SIGABRT (the program ended itself)";
    case SIGTRAP: return "SIGTRAP";
    case SIGSYS: return "SIGSYS";
    default: return "signal";
    }
}

// Runs one step of the report; a crash inside it comes back here (onSignal jumps) and the next step goes on
void step(void (*fn)())
{
    if (sigsetjmp(g_jump, 1) == 0) {
        g_canJump = 1;
        fn();
    } else {
        put("(this part of the report failed)\n");
    }
    g_canJump = 0;
    flushOut();
}

void restoreSignals()
{
    for (int i = 0; i < kSignalCount; ++i) {
        // ignored (inherited from the program that started this one): a crash must still end the process
        if (!(g_old[i].sa_flags & SA_SIGINFO) && g_old[i].sa_handler == SIG_IGN) g_old[i].sa_handler = SIG_DFL;
        sigaction(kSignals[i], &g_old[i], nullptr);
    }
}

// the report takes too long, or the program still runs after it: it ends now, with the signal of the crash
void onAlarm(int)
{
    struct sigaction sa = {};
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(g_signal, &sa, nullptr);
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, g_signal);
    pthread_sigmask(SIG_UNBLOCK, &s, nullptr);
    pthread_kill(pthread_self(), g_signal);          // ends the whole process
    _exit(128 + g_signal);                           // not reached
}

// by kill() and the like, not by an instruction that failed: Linux says so (0 and below), macOS gives a
// sent SIGSEGV the code of a real one
bool wasSent(const siginfo_t *si) { return si->si_code <= 0 || si->si_code == SI_USER || si->si_code == SI_QUEUE; }
#ifdef Q_OS_MACOS
constexpr bool kSentIsKnown = false;
#else
constexpr bool kSentIsKnown = true;
#endif

void writeReport(int sig, const siginfo_t *si)
{
    g_signal = sig;
    struct sigaction sa = {};
    sa.sa_handler = onAlarm;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGALRM, &sa, nullptr);
    sigset_t alarms;
    sigemptyset(&alarms);
    sigaddset(&alarms, SIGALRM);
    pthread_sigmask(SIG_UNBLOCK, &alarms, nullptr);
    alarm(kMaxSeconds);

    if (g_file < 0) g_file = ::open(g_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);   // opened at install
    if (g_file < 0) return;
    timespec mono = {}, wall = {};
    clock_gettime(CLOCK_MONOTONIC, &mono);
    clock_gettime(CLOCK_REALTIME, &wall);
    putStart(int64_t(wall.tv_sec), uint64_t(mono.tv_sec - g_started));
    put("reason: "); put(signalName(sig));
    if (sig == SIGSEGV || sig == SIGBUS) {
        if (si->si_code == SI_USER) put(", sent by another program");
        else if (!wasSent(si)) putFaultAddress(uint64_t(reinterpret_cast<uintptr_t>(si->si_addr)));
    }
    put("\n");
    putException();
    put("thread: "); put(pthread_equal(pthread_self(), g_mainThread) ? "main" : "other");
#ifdef Q_OS_LINUX
    char name[17] = {0};
    if (!pthread_equal(pthread_self(), g_mainThread) && prctl(PR_GET_NAME, name, 0, 0, 0) == 0 && name[0]) { put(" "); putName(name); }
#endif
    put("\nstack:\n");
    flushOut();
    step(loadModules);
    step([] { writeFrame(g_pc); });
    step(walkStack);
    step(scanStack);
    put("end\n");
    flushOut();
    fsync(g_file);
    ::close(g_file);
}

void onSignal(int sig, siginfo_t *si, void *context)
{
    const int savedErrno = errno;
    const uintptr_t self = reinterpret_cast<uintptr_t>(reinterpret_cast<void *>(pthread_self()));
    uintptr_t nobody = 0;
    if (getpid() != g_pid) {
        // a child process between fork and exec: not ours to report
    } else if (g_owner.compare_exchange_strong(nobody, self)) {
        readContext(context);
        writeReport(sig, si);
        g_finished = true;
        alarm(kMaxSeconds);                          // whatever happens now, the program does not stay
    } else if (nobody == self) {
        if (g_canJump) {                             // a crash inside the handler: only that step is lost
            g_canJump = 0;
            siglongjmp(g_jump, 1);
        }
    } else {
        // another thread crashed while the first report is written: it must not end the process before
        for (int i = 0; i < int(kMaxSeconds) * 20 && !g_finished; ++i) {
            const timespec t = {0, 50 * 1000 * 1000};
            nanosleep(&t, nullptr);
        }
    }
    // As if there had been no handler: the instruction runs again and fails again. What was sent
    // (abort, kill, a trap that does not repeat) is sent again, blocked, and arrives when this function
    // returns and the thread's own signal mask is back: at the original place, before the next instruction.
    // Where a sent signal cannot be told from a real one, it is always sent again.
    restoreSignals();
    if (!kSentIsKnown || sig == SIGABRT || sig == SIGTRAP || sig == SIGSYS || wasSent(si)) {
        sigset_t s;
        sigemptyset(&s);
        sigaddset(&s, sig);
        pthread_sigmask(SIG_BLOCK, &s, nullptr);
        pthread_kill(pthread_self(), sig);
    }
    errno = savedErrno;
}

// [iss-11] L-b the program ends normally: no crash, no file
void removeUnusedFile()
{
    if (g_file < 0 || g_owner.load() != 0 || getpid() != g_pid) return;
    ::close(g_file);
    g_file = -1;
    ::unlink(g_path);
}

// [iss-11] #37 a stack overflow leaves no room on the thread's own stack: the handler runs on a stack of
// its own, which every thread needs (sigaltstack is per thread). The main thread gets it at install, every
// thread started later when it starts (Linux: pthread_create below; macOS: the pthread introspection hook),
// and gives it back when it ends. Pages are only used when a handler runs.
constexpr size_t kSignalStack = 256 * 1024;

void *giveSignalStack()
{
    stack_t cur = {};
    if (sigaltstack(nullptr, &cur) == 0 && !(cur.ss_flags & SS_DISABLE)) return nullptr;   // has one
    void *mem = mmap(nullptr, kSignalStack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED) return nullptr;
    stack_t st = {};
    st.ss_sp = mem;
    st.ss_size = kSignalStack;
    if (sigaltstack(&st, nullptr) != 0) {
        munmap(mem, kSignalStack);
        return nullptr;
    }
    return mem;
}

void takeSignalStack(void *mem)
{
    if (!mem) return;
    stack_t off = {};
    off.ss_flags = SS_DISABLE;
    sigaltstack(&off, nullptr);
    munmap(mem, kSignalStack);
}

#ifdef Q_OS_MACOS
pthread_introspection_hook_t g_prevHook = nullptr;

void onThreadEvent(unsigned int event, pthread_t thread, void *addr, size_t size)
{
    // both events come on the thread itself
    if (event == PTHREAD_INTROSPECTION_THREAD_START && g_threadStacks.load()) {
        giveSignalStack();
    } else if (event == PTHREAD_INTROSPECTION_THREAD_TERMINATE) {
        stack_t cur = {};
        if (sigaltstack(nullptr, &cur) == 0 && !(cur.ss_flags & SS_DISABLE) && cur.ss_size == kSignalStack && !(cur.ss_flags & SS_ONSTACK))
            takeSignalStack(cur.ss_sp);
    }
    if (g_prevHook) g_prevHook(event, thread, addr, size);
}
#endif

bool installHandlers(const QString &path)
{
    const QByteArray p = QFile::encodeName(path);
    if (p.size() >= int(sizeof g_path)) return false;
    memcpy(g_path, p.constData(), size_t(p.size()) + 1);
    g_pid = getpid();
    g_mainThread = pthread_self();
    timespec mono = {};
    clock_gettime(CLOCK_MONOTONIC, &mono);
    g_started = mono.tv_sec;
    g_file = ::open(g_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
#ifdef Q_OS_LINUX
    g_mapsFd = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
#endif
    std::atexit(removeUnusedFile);
    giveSignalStack();   // the main thread's: kept to the end
    g_threadStacks = true;
#ifdef Q_OS_MACOS
    g_prevHook = pthread_introspection_hook_install(onThreadEvent);
#endif
    struct sigaction sa = {};
    sa.sa_sigaction = onSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    bool ok = true;
    for (int i = 0; i < kSignalCount; ++i) ok = sigaction(kSignals[i], &sa, &g_old[i]) == 0 && ok;
    return ok;
}

QByteArray buildId()
{
#ifdef Q_OS_LINUX
    QByteArray id;
    dl_iterate_phdr(onExecutable, &id);
    return "linux-" + QSysInfo::buildCpuArchitecture().toLatin1() + ' ' + id;
#elif defined(Q_OS_MACOS)
    _dyld_register_func_for_add_image(onImage);      // also calls it for every module loaded so far
    return "macos-" + QSysInfo::buildCpuArchitecture().toLatin1() + ' ' + g_uuid;
#else
    return QSysInfo::buildAbi().toLatin1();
#endif
}

#else
// =========================================================================== Windows
// A thread made at the start writes the report: the crashed one may have no stack left, and one that
// hangs (a lock held by the crashed thread) is given up. The file is open from the start, marked to be
// deleted when the program ends; writing a report takes that mark away.

LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
std::atomic<bool> g_threadGuarantee{false};
HANDLE g_go = nullptr, g_done = nullptr, g_main = nullptr;
DWORD g_helper = 0, g_mainThread = 0;
ULONGLONG g_started = 0;
LONG g_busy = 0;
EXCEPTION_POINTERS *g_pointers = nullptr;
const char *g_reason = nullptr;                      // not an exception: abort, qFatal
DWORD g_thread = 0;
CONTEXT g_context, g_ownContext;

// the name a module gives itself (its export table); no loader call, so no loader lock
const char *moduleName(const unsigned char *base)
{
    const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
    if (base == reinterpret_cast<const unsigned char *>(GetModuleHandleW(nullptr))) return kProgram;
    const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress || !dir.Size) return "unnamed";
    return reinterpret_cast<const char *>(base + reinterpret_cast<const IMAGE_EXPORT_DIRECTORY *>(base + dir.VirtualAddress)->Name);
}

void writeFrame(int index, DWORD64 a)
{
    MEMORY_BASIC_INFORMATION mi = {};
    const char *name = nullptr;
    DWORD64 base = 0;
    if (VirtualQuery(reinterpret_cast<const void *>(a), &mi, sizeof mi) && mi.State == MEM_COMMIT && mi.Type == MEM_IMAGE) {
        base = reinterpret_cast<DWORD64>(mi.AllocationBase);
        name = moduleName(static_cast<const unsigned char *>(mi.AllocationBase));
    }
    putFrame(index, name, a - base, false);
    flushOut();
}

const char *codeName(DWORD code)
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "invalid instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "division by zero";
    case EXCEPTION_IN_PAGE_ERROR: return "a program file could not be read";
    case EXCEPTION_BREAKPOINT: return "breakpoint";
    default: return "exception";
    }
}

void writeReport()
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const uint64_t t = (uint64_t(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10000000 - 11644473600ULL;
    putStart(int64_t(t), (GetTickCount64() - g_started) / 1000);
    put("reason: ");
    if (g_reason) {
        put(g_reason);
    } else {
        const EXCEPTION_RECORD *r = g_pointers->ExceptionRecord;
        put(codeName(r->ExceptionCode)); put(" "); putHex(r->ExceptionCode);
        if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) putFaultAddress(r->ExceptionInformation[1]);
    }
    put("\n");
    putException();
    put("thread: "); put(g_thread == g_mainThread ? "main" : "other");
    put("\nstack:\n");
    flushOut();
    // the file stays from here on
    FILE_DISPOSITION_INFO keep = {FALSE};
    SetFileInformationByHandle(g_file, FileDispositionInfo, &keep, sizeof keep);

    g_context = *g_pointers->ContextRecord;
    for (int i = 0; i < kMaxFrames; ++i) {
        writeFrame(i, g_context.Rip);
        DWORD64 base = 0;
        if (PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(g_context.Rip, &base, nullptr)) {
            void *data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, g_context.Rip, f, &g_context, &data, &frame, nullptr);
        } else {                                     // a function without a frame, or a call through a bad pointer
            g_context.Rip = *reinterpret_cast<const DWORD64 *>(g_context.Rsp);
            g_context.Rsp += 8;
        }
        if (!g_context.Rip) break;
    }
}

DWORD WINAPI helper(void *)
{
    const HANDLE events[] = {g_go, g_main};
    if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0) {
        // The main thread ended but the program did not (wine does that after a stack overflow): without it
        // there is only a dead window. An ordinary end of the program ends this thread within the pause.
        Sleep(2000);
        TerminateProcess(GetCurrentProcess(), EXCEPTION_STACK_OVERFLOW);
    }
    writeReport();
    put("end\n");
    flushOut();
    FlushFileBuffers(g_file);
    SetEvent(g_done);
    return 0;
}

void report(EXCEPTION_POINTERS *p, const char *reason)
{
    if (GetCurrentThreadId() == g_helper) {          // a crash while writing the report: what is written stays
        flushOut();
        SetEvent(g_done);
        Sleep(INFINITE);
    }
    if (InterlockedCompareExchange(&g_busy, 1, 0) == 0) {
        g_pointers = p;
        g_reason = reason;
        g_thread = GetCurrentThreadId();
        SetEvent(g_go);
    }
    WaitForSingleObject(g_done, kMaxSeconds * 1000);
}

LONG WINAPI onException(EXCEPTION_POINTERS *p)
{
    // a C++ exception nobody catches is an ordinary one for the C++ runtime: it calls terminate() next
    if ((p->ExceptionRecord->ExceptionCode & 0x20ffffff) != 0x20474343) report(p, nullptr);
    return g_prevFilter ? g_prevFilter(p) : EXCEPTION_CONTINUE_SEARCH;
}

void reportHere(const char *reason)
{
    if (g_busy) return;
    static EXCEPTION_POINTERS here = {nullptr, &g_ownContext};
    RtlCaptureContext(&g_ownContext);
    report(&here, reason);
}

void onAbort(int)
{
    reportHere("abort (the program ended itself)");
}

bool installHandlers(const QString &path)
{
    g_file = CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()), GENERIC_WRITE | DELETE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_file == INVALID_HANDLE_VALUE) return false;
    FILE_DISPOSITION_INFO drop = {TRUE};
    SetFileInformationByHandle(g_file, FileDispositionInfo, &drop, sizeof drop);
    g_started = GetTickCount64();
    g_mainThread = GetCurrentThreadId();
    g_go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_go || !g_done || !DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main, SYNCHRONIZE, FALSE, 0)) return false;
    HANDLE t = CreateThread(nullptr, 64 * 1024, helper, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, &g_helper);
    if (!t) return false;
    CloseHandle(t);
    ULONG room = 64 * 1024;                          // left for the handler after a stack overflow
    SetThreadStackGuarantee(&room);
    g_threadGuarantee = true;                        // [iss-11] #37 and for every thread started from now on
    g_prevFilter = SetUnhandledExceptionFilter(onException);
    signal(SIGABRT, onAbort);
    return true;
}

QByteArray buildId()
{
    const auto *base = reinterpret_cast<const unsigned char *>(GetModuleHandleW(nullptr));
    const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<const IMAGE_DOS_HEADER *>(base)->e_lfanew);
    return "windows-" + QSysInfo::buildCpuArchitecture().toLatin1() + ' ' + QByteArray::number(nt->FileHeader.TimeDateStamp, 16) + '-'
        + QByteArray::number(nt->OptionalHeader.SizeOfImage, 16);
}
#endif

QString newFile(const QString &profileDir) { return QDir(profileDir).filePath(QStringLiteral("crash-new.txt")); }

} // namespace

bool install(const QString &profileDir)
{
    if (g_installed) return true;
    const QString fresh = newFile(profileDir);
    if (QFileInfo(fresh).size() > 0) {
        QFile::remove(crashFile(profileDir));
        g_previous = QFile::rename(fresh, crashFile(profileDir));
    } else {
        QFile::remove(fresh);
    }
    const QByteArray head = "OctoMX crash file 1\nversion: " MX_VERSION_FULL "\nbuild: " + buildId()
        + "\nsystem: " + (QSysInfo::prettyProductName() + QStringLiteral(", ") + QSysInfo::kernelType() + QLatin1Char(' ')
                          + QSysInfo::kernelVersion() + QStringLiteral(", ") + QSysInfo::currentCpuArchitecture()).toLatin1()
        + "\nqt: " + qVersion() + '\n';
    g_headerSize = qMin(size_t(head.size()), sizeof g_header);
    memcpy(g_header, head.constData(), g_headerSize);
    g_installed = installHandlers(fresh);
    g_prevTerminate = std::set_terminate(onTerminate);
    return g_installed;
}

bool previousSessionCrashed() { return g_previous; }

QString crashFile(const QString &profileDir) { return QDir(profileDir).filePath(QStringLiteral("crash.txt")); }

QDateTime crashTime(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("^time: .* UTC \\((\\d{9,11})\\)$"), QRegularExpression::MultilineOption);
    const QRegularExpressionMatch m = re.match(text);
    return m.hasMatch() ? QDateTime::fromSecsSinceEpoch(m.captured(1).toLongLong()) : QDateTime();
}

void noteQtFatal()
{
#ifdef Q_OS_WIN
    if (g_installed) reportHere("qFatal (the program ended itself)");
#endif
}

} // namespace mx::crash

// [iss-11] L-d not in a sanitizer build: the sanitizer's own pthread_create must stay the one called
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define MX_NO_THREAD_HOOK 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define MX_NO_THREAD_HOOK 1
#endif

#if defined(Q_OS_LINUX) && !defined(MX_NO_THREAD_HOOK)
// [iss-11] #37 every thread started in this program (ours, Qt's, libtorrent's) goes through here: it gets
// its own signal stack when it starts and gives it back when it ends, so that a stack overflow in any thread
// leaves a crash file. This definition in the program comes before the C library's; that one does the work.
namespace {
struct ThreadStart {
    void *(*fn)(void *);
    void *arg;
};

struct SignalStackHolder {
    void *mem = mx::crash::giveSignalStack();
    ~SignalStackHolder() { mx::crash::takeSignalStack(mem); }   // also on pthread_exit (an unwind) and a cancel
};

void *startThread(void *p)
{
    const ThreadStart s = *static_cast<ThreadStart *>(p);
    delete static_cast<ThreadStart *>(p);
    SignalStackHolder holder;
    return s.fn(s.arg);
}
} // namespace

// glibc's own name for it (a static program has it when its object is linked in; a shared C library hides it)
extern "C" int __pthread_create_2_1(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) __attribute__((weak));

extern "C" int pthread_create(pthread_t *__restrict thread, const pthread_attr_t *__restrict attr, void *(*fn)(void *),
                              void *__restrict arg) noexcept
{
    // [iss-11] L-d the C library's: by name, else (glibc) by the versions it has had, else its internal name if
    // it is in the program. A statically linked program has no C library to find here: the wrapper is left out
    // of such builds (src/api/CMakeLists.txt, as for sanitizer builds), so a shared C library is always there.
    using Real = int (*)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
    static const Real real = [] {
        void *f = dlsym(RTLD_NEXT, "pthread_create");
#ifdef __GLIBC__
        for (const char *v : {"GLIBC_2.34", "GLIBC_2.2.5", "GLIBC_2.17", "GLIBC_2.1", "GLIBC_2.0"})
            if (!f) f = dlvsym(RTLD_NEXT, "pthread_create", v);
#endif
        if (!f) f = reinterpret_cast<void *>(&__pthread_create_2_1);   // weak: null unless linked in
        return reinterpret_cast<Real>(f);
    }();
    if (!real) {   // no C library function at all: nothing can make a thread, with or without this wrapper
        static const char msg[] = "octomx: pthread_create of the C library not found\n";
        [[maybe_unused]] const ssize_t n = ::write(2, msg, sizeof msg - 1);
        return ENOSYS;
    }
    if (!mx::crash::g_threadStacks.load()) return real(thread, attr, fn, arg);
    auto *s = new (std::nothrow) ThreadStart{fn, arg};
    if (!s) return real(thread, attr, fn, arg);
    const int r = real(thread, attr, startThread, s);
    if (r != 0) delete s;
    return r;
}
#endif

#ifdef Q_OS_WIN
// [iss-11] #37 every thread started in this program: room kept on its stack for the handler after a stack
// overflow (SetThreadStackGuarantee is per thread; the main thread's is set at install). Called by the system
// in the new thread before it runs (a TLS callback of the program).
namespace {
void NTAPI onThreadAttach(PVOID, DWORD reason, PVOID)
{
    if (reason != DLL_THREAD_ATTACH || !mx::crash::g_threadGuarantee.load()) return;
    ULONG room = 32 * 1024;
    SetThreadStackGuarantee(&room);
}
} // namespace
extern "C" __attribute__((used, section(".CRT$XLM"))) const PIMAGE_TLS_CALLBACK mx_crash_thread_attach = onThreadAttach;
#endif

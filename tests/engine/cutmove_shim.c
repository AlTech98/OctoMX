// SPDX-License-Identifier: GPL-3.0-or-later
// [net-611] Test shim of tst_engine_cutmove (taken over from the second review of 6.11; Linux, preloaded into the child):
// a move to another drive, cut.
//   REV2_EXDEV=<part>           rename() to a path that contains <part> fails with EXDEV (libtorrent copies then)
//   REV2_KILL_COPY_AT=<n>       the n-th copy_file_range() SIGKILLs the process before it copies
//   REV2_KILL_TRUNC_AT=<n>      the n-th ftruncate() (counted while it is set) is done, then SIGKILL: the copy of a file
//                               has its full size and none of its data
//   REV2_SLOW_AFTER_TRUNC=<n>   from the n-th ftruncate() on, each copy_file_range() waits REV2_SLOW_COPY_MS first and
//                               copies at most 64 KiB (libtorrent asks again for the rest): a stop cuts the copy
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int rename(const char *a, const char *b)
{
    static int (*real)(const char *, const char *) = 0;
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    const char *x = getenv("REV2_EXDEV");
    if (x && *x && b && strstr(b, x)) {
        errno = EXDEV;
        return -1;
    }
    return real(a, b);
}

static int g_truncs = 0;   /* ftruncate() calls while REV2_SLOW_AFTER_TRUNC is set */
ssize_t copy_file_range(int fd_in, off_t *off_in, int fd_out, off_t *off_out, size_t len, unsigned int flags)
{
    static int calls = 0;
    const char *k = getenv("REV2_KILL_COPY_AT");
    if (k && *k && ++calls >= atoi(k)) raise(SIGKILL);
    const char *slow = getenv("REV2_SLOW_COPY_MS");   /* each call waits first: a long copy */
    const char *after = getenv("REV2_SLOW_AFTER_TRUNC");
    if (slow && *slow && (!after || g_truncs >= atoi(after))) {
        usleep((useconds_t)atoi(slow) * 1000);
        if (len > 65536) len = 65536;
    }
    return syscall(SYS_copy_file_range, fd_in, off_in, fd_out, off_out, len, flags);
}

// REV2_KILL_TRUNC_AT: the n-th ftruncate() (counted while it is set) is done, then SIGKILL: the copy of a file has its
// full size and none of its data
static int trunc_hit(void)
{
    if (getenv("REV2_SLOW_AFTER_TRUNC")) ++g_truncs;
    static int calls = 0;
    const char *k = getenv("REV2_KILL_TRUNC_AT");
    return k && *k && ++calls >= atoi(k);
}
int ftruncate(int fd, off_t len)
{
    int r = (int)syscall(SYS_ftruncate, fd, len);
    if (trunc_hit()) raise(SIGKILL);
    return r;
}
int ftruncate64(int fd, off_t len)
{
    int r = (int)syscall(SYS_ftruncate, fd, len);
    if (trunc_hit()) raise(SIGKILL);
    return r;
}

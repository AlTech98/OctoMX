// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] Test shim of the second review of Rename...: forces the fallbacks of mx::names::renameNoReplace and
// kills the process inside them (preloaded into the children of tst_engine_rename_review2, Linux only).
//   REVIEW_NOREPLACE_EINVAL=1   renameat2(..., RENAME_NOREPLACE) fails with EINVAL (a file system without it)
//   REVIEW_KILL_UNLINK=<suffix> the first unlink() of a path ending with <suffix> SIGKILLs the process before
//                               it unlinks (the stop between link() and unlink())
//   REVIEW_NO_HARDLINKS=1       link() fails with EPERM (FAT, some network disks): the placeholder path
//   REVIEW_KILL_RENAME=<suffix> the first rename() to a path ending with <suffix> SIGKILLs the process before
//                               it renames (the stop between the placeholder and the rename)
//   REVIEW_SLOW_RENAME=<part>   [del-611] every rename() to a path that contains <part> waits REVIEW_SLOW_RENAME_MS
//                               (default 3000) first: a move of a torrent's files that takes long (libtorrent's
//                               move_storage renames file by file on one drive)
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int ends(const char *p, const char *env)
{
    const char *t = getenv(env);
    if (!t || !*t || !p) return 0;
    size_t n = strlen(p), m = strlen(t);
    return n >= m && strcmp(p + n - m, t) == 0;
}

int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags)
{
    static int (*real)(int, const char *, int, const char *, unsigned int) = 0;
    if (!real) real = (int (*)(int, const char *, int, const char *, unsigned int))dlsym(RTLD_NEXT, "renameat2");
    if ((flags & 1 /* RENAME_NOREPLACE */) && getenv("REVIEW_NOREPLACE_EINVAL")) {
        errno = EINVAL;
        return -1;
    }
    return real(olddirfd, oldpath, newdirfd, newpath, flags);
}

int unlink(const char *path)
{
    static int (*real)(const char *) = 0;
    if (!real) real = (int (*)(const char *))dlsym(RTLD_NEXT, "unlink");
    if (ends(path, "REVIEW_KILL_UNLINK")) {
        fprintf(stderr, "fallback_shim: SIGKILL before unlink(%s)\n", path);
        kill(getpid(), SIGKILL);
    }
    return real(path);
}

int link(const char *a, const char *b)
{
    static int (*real)(const char *, const char *) = 0;
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "link");
    if (getenv("REVIEW_NO_HARDLINKS")) {
        errno = EPERM;
        return -1;
    }
    return real(a, b);
}

int rename(const char *a, const char *b)
{
    static int (*real)(const char *, const char *) = 0;
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    if (ends(b, "REVIEW_KILL_RENAME")) {
        fprintf(stderr, "fallback_shim: SIGKILL before rename(%s)\n", b);
        kill(getpid(), SIGKILL);
    }
    const char *slow = getenv("REVIEW_SLOW_RENAME");   /* [del-611] */
    if (slow && *slow && b && strstr(b, slow)) {
        const char *ms = getenv("REVIEW_SLOW_RENAME_MS");
        const long n = ms && *ms ? atol(ms) : 3000;
        fprintf(stderr, "fallback_shim: rename(%s) waits %ld ms\n", b, n);
        usleep((useconds_t)(n * 1000));
    }
    return real(a, b);
}

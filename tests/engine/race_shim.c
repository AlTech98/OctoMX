// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] Test shim of the review of Rename...: makes "the target appears between the check and the rename"
// deterministic (ctest engine_engine_rename_race, Linux only).
// LD_PRELOAD=race_shim.so; while REVIEW_RACE_TARGET is set in the environment, the first rename() /
// renameat2() whose new path ends with that string first creates the target with the bytes of
// REVIEW_RACE_CONTENT (as another download finishing into that name at that moment would), then does
// the real call. Everything else is passed through unchanged.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void plant(const char *newpath)
{
    const char *t = getenv("REVIEW_RACE_TARGET");
    if (!t || !*t || !newpath) return;
    size_t n = strlen(newpath), m = strlen(t);
    if (n < m || strcmp(newpath + n - m, t) != 0) return;
    const char *c = getenv("REVIEW_RACE_CONTENT");
    int fd = open(newpath, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd >= 0) {
        if (c) { ssize_t w = write(fd, c, strlen(c)); (void)w; }
        close(fd);
        fprintf(stderr, "race_shim: planted %s before the rename\n", newpath);
    }
    unsetenv("REVIEW_RACE_TARGET");
}

int rename(const char *oldpath, const char *newpath)
{
    static int (*real)(const char *, const char *) = 0;
    if (!real) real = (int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename");
    plant(newpath);
    return real(oldpath, newpath);
}

int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags)
{
    static int (*real)(int, const char *, int, const char *, unsigned int) = 0;
    if (!real) real = (int (*)(int, const char *, int, const char *, unsigned int))dlsym(RTLD_NEXT, "renameat2");
    plant(newpath);
    return real(olddirfd, oldpath, newdirfd, newpath, flags);
}

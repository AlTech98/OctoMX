// SPDX-License-Identifier: GPL-3.0-or-later
#include "mx/child_process.h"

#include <QtCore/QProcess>

#include <atomic>

#ifdef Q_OS_UNIX
#include <sys/resource.h>
#endif

namespace mx::child {

namespace {
std::atomic<qint64> s_startLimit{-1};
}

void setStartFileLimit(qint64 soft)
{
    if (s_startLimit.load() < 0) s_startLimit = soft;   // the first one: what the program was started with
}

qint64 startFileLimit() { return s_startLimit.load(); }

void prepare(QProcess *p)
{
#ifdef Q_OS_UNIX
    // runs in the child between fork and exec: system calls only
    p->setChildProcessModifier([] {
        const qint64 want = s_startLimit.load();
        if (want < 0) return;
        rlimit r = {};
        if (getrlimit(RLIMIT_NOFILE, &r) != 0 || (r.rlim_cur != RLIM_INFINITY && r.rlim_cur <= rlim_t(want))) return;
        r.rlim_cur = rlim_t(want);
        setrlimit(RLIMIT_NOFILE, &r);
    });
#else
    Q_UNUSED(p)
#endif
}

bool startDetached(const QString &program, const QStringList &args, const QString &workDir, qint64 *pid)
{
    QProcess p;
    p.setProgram(program);
    p.setArguments(args);
    if (!workDir.isEmpty()) p.setWorkingDirectory(workDir);
    prepare(&p);
    return p.startDetached(pid);
}

} // namespace mx::child

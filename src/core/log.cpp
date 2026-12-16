// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/log.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>
#include <QtCore/QFile>
#include <QtCore/QMutex>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>

#include "mx/crash_handler.h"

Q_LOGGING_CATEGORY(lcCore, "mx.core")
Q_LOGGING_CATEGORY(lcDb, "mx.db")
Q_LOGGING_CATEGORY(lcLibrary, "mx.library")
Q_LOGGING_CATEGORY(lcSearch, "mx.search")
Q_LOGGING_CATEGORY(lcNet, "mx.net")
Q_LOGGING_CATEGORY(lcChat, "mx.chat")
Q_LOGGING_CATEGORY(lcEngine, "mx.engine")

namespace mx {
namespace {

struct LogState {
    QMutex mutex;
    QFile file;
    QString path;
    std::atomic<qint64> maxBytes{5 * 1024 * 1024};   // [freeze-611] read without the lock that a write holds
    std::atomic<int> keep{5};
    std::atomic<bool> keepKnown{false};   // the user's number was read (setLogLimits); before that no old log is removed
    bool alsoStderr = true;
    std::atomic<int> minLevel{1};
    QtMessageHandler previous = nullptr;
    bool installed = false;
    // [freeze-611] the lines are written by a thread of their own: a write to the log waited for the disk on the
    // thread that logged (the main thread: 0.3 to 1.7 s at a time on a busy disk, measured, ext4 waiting for its
    // journal), and every other thread that logged meanwhile waited for the lock
    std::mutex queueMutex;
    std::condition_variable wake, idle;
    std::deque<QByteArray> queue;
    std::thread writer;
    bool writing = false;
    bool stop = false;
    QString pathShown;   // s.path for logFilePath(), under queueMutex: the file's lock may wait for the disk
    ~LogState()
    {
        {
            std::lock_guard<std::mutex> l(queueMutex);
            stop = true;
        }
        wake.notify_all();
        if (writer.joinable()) writer.join();   // what is queued is written first
    }
};

LogState &state()
{
    static LogState s;
    return s;
}

// [audit-611] old logs above the number kept (that number was lowered): octomx.<n>.log with n > keep
void dropBeyondKeepLocked(const LogState &s)
{
    if (s.path.isEmpty() || !s.keepKnown) return;
    const QFileInfo fi(s.path);
    const QString stem = fi.completeBaseName();   // "octomx"
    static const QRegularExpression re(QStringLiteral("^(.+)\\.([0-9]+)\\.log$"));
    for (const QString &n : fi.dir().entryList({stem + QStringLiteral(".*.log")}, QDir::Files)) {
        const QRegularExpressionMatch m = re.match(n);
        if (m.hasMatch() && m.captured(1) == stem && m.captured(2).toInt() > s.keep) fi.dir().remove(n);
    }
}

void rotateLocked(LogState &s)
{
    s.file.close();
    const QString base = s.path.left(s.path.size() - 4); // strip ".log"
    int last = s.keep;
    if (!s.keepKnown)   // every old log moves up by one, none falls out
        for (last = 1; QFile::exists(base + QStringLiteral(".%1.log").arg(last));) ++last;
    QFile::remove(base + QStringLiteral(".%1.log").arg(last));
    for (int i = last - 1; i >= 1; --i)
        QFile::rename(base + QStringLiteral(".%1.log").arg(i), base + QStringLiteral(".%1.log").arg(i + 1));
    QFile::rename(s.path, base + QStringLiteral(".1.log"));
    dropBeyondKeepLocked(s);
    s.file.setFileName(s.path);
    if (!s.file.open(QIODevice::Append | QIODevice::Text)) return;
}

void writeLines(LogState &s, const std::deque<QByteArray> &lines)
{
    QMutexLocker l(&s.mutex);
    if (!s.file.isOpen()) return;
    for (const QByteArray &line : lines) {
        s.file.write(line);
        if (s.file.size() > s.maxBytes) {
            s.file.flush();
            rotateLocked(s);
            if (!s.file.isOpen()) return;
        }
    }
    s.file.flush();
}

void writerLoop(LogState *s)
{
    std::unique_lock<std::mutex> lock(s->queueMutex);
    for (;;) {
        s->wake.wait(lock, [s] { return s->stop || !s->queue.empty(); });
        if (s->queue.empty()) return;   // asked to stop, everything written
        std::deque<QByteArray> lines;
        lines.swap(s->queue);
        s->writing = true;
        lock.unlock();
        writeLines(*s, lines);
        lock.lock();
        s->writing = false;
        s->idle.notify_all();
    }
}

void flushQueue(LogState &s)
{
    std::unique_lock<std::mutex> lock(s.queueMutex);
    if (s.writer.joinable() && std::this_thread::get_id() == s.writer.get_id()) return;
    s.idle.wait(lock, [&s] { return s.queue.empty() && !s.writing; });
}

void handler(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    LogState &s = state();
    int level = 0;
    char c = 'D';
    switch (type) {
    case QtDebugMsg:    level = 0; c = 'D'; break;
    case QtInfoMsg:     level = 1; c = 'I'; break;
    case QtWarningMsg:  level = 2; c = 'W'; break;
    case QtCriticalMsg: level = 3; c = 'C'; break;
    case QtFatalMsg:    level = 4; c = 'F'; break;
    }
    if (level >= s.minLevel.load() || level >= 2) {
        const QByteArray line = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")).toUtf8()
            + ' ' + c + ' ' + (ctx.category ? QByteArray(ctx.category) : QByteArray("default")) + ": "
            + msg.toUtf8() + '\n';
        if (type == QtFatalMsg) {   // the program ends now: what is queued, then this line, from this thread
            flushQueue(s);
            writeLines(s, {line});
        } else {
            {
                std::lock_guard<std::mutex> l(s.queueMutex);
                s.queue.push_back(line);
                if (!s.writer.joinable() && !s.stop) s.writer = std::thread(writerLoop, &s);
            }
            s.wake.notify_one();
        }
    }
    if (type == QtFatalMsg) crash::noteQtFatal();   // [crash-1]
    if (s.alsoStderr && s.previous)
        s.previous(type, ctx, msg);
}

} // namespace

void installLogHandler(const QString &profileDir, qint64 maxBytes, int keep, bool alsoStderr, int minLevel)
{
    LogState &s = state();
    flushQueue(s);   // [freeze-611] the lines of the file before go there
    {
        QMutexLocker l(&s.mutex);
        QDir().mkpath(profileDir + QStringLiteral("/logs"));
        s.path = profileDir + QStringLiteral("/logs/octomx.log");
        s.maxBytes = qMax<qint64>(64 * 1024, maxBytes);
        s.keep = keep > 0 ? keep : 5;
        s.keepKnown = keep > 0;
        s.alsoStderr = alsoStderr;
        s.minLevel = minLevel;
        if (s.file.isOpen()) s.file.close();
        s.file.setFileName(s.path);
        if (!s.file.open(QIODevice::Append | QIODevice::Text))
            fprintf(stderr, "octomx: cannot open log file %s\n", qPrintable(s.path));
        if (s.file.size() > s.maxBytes) rotateLocked(s);
        else dropBeyondKeepLocked(s);
        std::lock_guard<std::mutex> q(s.queueMutex);
        s.pathShown = s.path;
    }
    if (!s.installed) {
        s.previous = qInstallMessageHandler(handler);
        s.installed = true;
    }
    QLoggingCategory::setFilterRules(minLevel <= 0 ? QStringLiteral("mx.*.debug=true")
                                                   : QStringLiteral("mx.*.debug=false"));
}

void setLogLimits(qint64 maxBytes, int keep)
{
    LogState &s = state();
    QMutexLocker l(&s.mutex);
    s.maxBytes = qMax<qint64>(64 * 1024, maxBytes);
    s.keep = qMax(1, keep);
    s.keepKnown = true;
    if (s.file.isOpen() && s.file.size() > s.maxBytes) rotateLocked(s);
    else if (!s.path.isEmpty()) dropBeyondKeepLocked(s);   // [audit-611]
}

qint64 logMaxBytes()
{
    return state().maxBytes;
}

int logKeepFiles()
{
    return state().keep;
}

void setLogLevel(const QString &level)
{
    const QString l = level.toLower();
    const int v = l == QLatin1String("debug") ? 0 : l == QLatin1String("warning") ? 2 : 1;
    state().minLevel = v;
    QLoggingCategory::setFilterRules(v <= 0 ? QStringLiteral("mx.*.debug=true")
                                            : QStringLiteral("mx.*.debug=false"));
}

void flushLog()
{
    flushQueue(state());
}

void uninstallLogHandler()
{
    LogState &s = state();
    if (!s.installed) return;
    qInstallMessageHandler(s.previous);
    s.installed = false;
    flushQueue(s);   // [freeze-611] the lines still queued go to this file
    QMutexLocker l(&s.mutex);
    s.file.close();
    s.path.clear();
    std::lock_guard<std::mutex> q(s.queueMutex);
    s.pathShown.clear();
}

QString logFilePath()
{
    LogState &s = state();
    std::lock_guard<std::mutex> l(s.queueMutex);
    return s.pathShown;
}

} // namespace mx

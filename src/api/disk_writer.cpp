// SPDX-License-Identifier: GPL-3.0-or-later
// [freeze-611] see mx/disk_writer.h
#include "mx/disk_writer.h"
#include "mx/durable_file.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtCore/QSaveFile>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace mx::diskwriter {

namespace {

struct Job {
    QString path;
    QByteArray data;
    int flags = 0;
    QPointer<QObject> context;
    QObject *receiver = nullptr;   // what the answer is posted to: the application object for the main thread
    Done done;
};

class Writer {
public:
    ~Writer()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        if (!m_thread.joinable()) return;
        m_stop = true;
        m_wake.notify_all();
        lock.unlock();
        m_thread.join();   // the queue is written first (run() ends only when it is empty)
    }

    void add(Job job)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_queue.begin(); it != m_queue.end(); ++it)
            if (it->path == job.path) {   // not started yet: the newer content replaces it
                m_queue.erase(it);
                break;
            }
        m_queue.push_back(std::move(job));
        if (!m_thread.joinable()) m_thread = std::thread([this] { run(); });
        m_wake.notify_all();
    }

    bool busyWith(const QString &path) const
    {
        if (path.isEmpty()) return !m_queue.empty() || !m_current.isNull();
        if (m_current == path) return true;
        for (const Job &j : m_queue)
            if (j.path == path) return true;
        return false;
    }

    bool flush(const QString &path, int timeoutMs)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        const auto until = [&] { return !busyWith(path); };
        if (timeoutMs < 0) {
            m_idle.wait(lock, until);
            return true;
        }
        return m_idle.wait_for(lock, std::chrono::milliseconds(timeoutMs), until);
    }

    bool pending(const QString &path, QByteArray *data)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_queue.rbegin(); it != m_queue.rend(); ++it)
            if (it->path == path) {
                if (data) *data = it->data;
                return true;
            }
        if (m_current == path) {
            if (data) *data = m_currentData;
            return true;
        }
        return false;
    }

    int done() const { return m_done.load(); }
    void setDelay(int ms) { m_delayMs.store(ms); }

private:
    void run()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        for (;;) {
            m_wake.wait(lock, [this] { return m_stop || !m_queue.empty(); });
            if (m_queue.empty()) return;   // asked to stop, everything written
            Job job = std::move(m_queue.front());
            m_queue.pop_front();
            m_current = job.path;
            m_currentData = job.data;
            lock.unlock();
            QString error;
            const bool ok = write(job, &error);
            if (job.done && job.receiver) {
                // posted to an object that lives as long as the program (the context may go meanwhile: looked at
                // on its own thread, when the answer arrives)
                QMetaObject::invokeMethod(
                    job.receiver,
                    [done = std::move(job.done), context = job.context, ok, error] {
                        if (context) done(ok, error);
                    },
                    Qt::QueuedConnection);
            }
            m_done.fetch_add(1);
            lock.lock();
            m_current.clear();
            m_currentData.clear();
            m_idle.notify_all();
        }
    }

    bool write(const Job &job, QString *error)
    {
        if (const int ms = m_delayMs.load(); ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        QDir().mkpath(QFileInfo(job.path).absolutePath());
        QSaveFile f(job.path);
        if (!f.open(QIODevice::WriteOnly)) {
            *error = QStringLiteral("cannot write: ") + f.errorString();
            return false;
        }
        if (f.write(job.data) != job.data.size()) {
            *error = QStringLiteral("cannot write: ") + f.errorString();
            f.cancelWriting();
            f.commit();
            return false;
        }
        if (job.flags & SyncBeforeReplace) durable::syncFile(f);
        if (!f.commit()) {
            *error = QStringLiteral("cannot commit: ") + f.errorString();
            return false;
        }
        return true;
    }

    std::mutex m_mutex;
    std::condition_variable m_wake, m_idle;
    std::deque<Job> m_queue;
    QString m_current;
    QByteArray m_currentData;
    std::thread m_thread;
    bool m_stop = false;
    std::atomic<int> m_done{0};
    std::atomic<int> m_delayMs{0};
};

Writer &writer()
{
    static Writer w;
    return w;
}

QString key(const QString &path) { return QDir::cleanPath(QFileInfo(path).absoluteFilePath()); }

} // namespace

void replace(const QString &path, const QByteArray &data, int flags, QObject *context, Done done)
{
    QObject *receiver = nullptr;
    if (context && done) {
        QCoreApplication *app = QCoreApplication::instance();
        receiver = app && context->thread() == app->thread() ? static_cast<QObject *>(app) : context;
    }
    writer().add(Job{key(path), data, flags, QPointer<QObject>(context), receiver, std::move(done)});
}

bool flush(const QString &path, int timeoutMs) { return writer().flush(path.isEmpty() ? QString() : key(path), timeoutMs); }

bool pending(const QString &path, QByteArray *data) { return writer().pending(key(path), data); }

int writesDone() { return writer().done(); }

void setWriteDelayForTest(int ms) { writer().setDelay(ms); }

} // namespace mx::diskwriter

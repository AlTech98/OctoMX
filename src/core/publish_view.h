// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX core: [pubview] where a shared file is really published, per network (mx/publish_info.h).
//
// One file: the core's own gates first (the network off, kept from running, not connected; the file not hashed,
// empty, without the hash the network needs), then the plugin's publishInfo() for what only it knows. A few
// calls per network, nothing read from the disk: the Shared Files page asks for the rows on the screen.
//
// A folder: the totals per network and state over every file below it. They are counted in steps on the
// window's thread (the plugins are not thread-safe), at most stepFiles() files per turn of the event loop; the
// list of the folder's files is taken from the library on a worker thread (Library::files is thread-safe), so
// the window's thread never makes a pass over all files. A result is kept and given out again for
// kFreshMs; asking later starts a new count and gives the last one meanwhile; totalsReady(folder) says when a
// count is complete.
//
// Shutdown: the list is read on a worker thread from a plain Library pointer. stop() (the destructor, and
// ~Library before anything of the library goes) ends the counts and waits for a list being read; no count starts
// after it.
#pragma once

#include <QtCore/QDateTime>
#include <QtCore/QFuture>
#include <atomic>
#include <functional>
#include <memory>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QPointer>

#include "mx/plugin.h"
#include "mx/publish_info.h"

namespace mx {

class Library;
class NetworkManager;

class PublishView : public QObject {
    Q_OBJECT
public:
    static constexpr int kFreshMs = 5000;   // a folder's totals are counted again when older than this

    PublishView(NetworkManager *net, Library *library, QObject *parent = nullptr);
    ~PublishView() override;
    void stop();                     // ends every count and waits for a list being read; for good
    bool stopped() const { return m_stopped; }
    int readsRunning() const { return m_readsRunning->load(); }   // tests: reads of the file list not finished

    QList<PublishInfo> forFile(const SharedFile &f) const;
    QList<PublishInfo> forPath(const QString &path) const;   // empty: not a shared file
    QList<PublishTotals> totals(const QString &folder);      // the last count (maybe empty); starts one when stale
    QDateTime countedAt(const QString &folder) const;        // when that count completed (invalid: none yet)

    // tests: the files without a Library. `list` runs on a worker thread (it must only read what it captured);
    // `find` on the window's thread
    using Lister = std::function<QList<SharedFile>(const QString &folder)>;
    using Finder = std::function<bool(const QString &path, SharedFile *out)>;
    void setFileSource(Lister list, Finder find) { m_list = std::move(list); m_find = std::move(find); }
    // tests: files per step, and what the view asked so far
    void setStepFiles(int n) { m_stepFiles = qMax(1, n); }
    int stepFiles() const { return m_stepFiles; }
    qint64 pluginCalls() const { return m_pluginCalls; }   // publishInfo() calls on plugins
    int largestStep() const { return m_largestStep; }      // the most files one step of a count took
    int countsStarted() const { return m_countsStarted; }

signals:
    void totalsReady(const QString &folder);

private:
    struct Gate {
        QPointer<NetworkPlugin> plugin;
        PublishState state = PublishState::NotKnown;   // NotKnown: ask the file and the plugin
        PublishReason reason = PublishReason::None;
    };
    struct Count {
        QList<SharedFile> files;
        int next = 0;
        QList<Gate> gates;
        QHash<int, PublishTotals> sums;   // by Net
        bool running = false;
        QDateTime done;                   // when the last count completed
        QList<PublishTotals> result;
    };
    QList<Gate> gates() const;
    PublishInfo infoFor(const Gate &g, const SharedFile &f) const;
    void startCount(const QString &key);
    void step(const QString &key);

    QPointer<NetworkManager> m_net;
    QPointer<Library> m_library;
    Lister m_list;
    Finder m_find;
    QHash<QString, Count> m_counts;   // by normalised folder
    QHash<quint64, QFuture<QList<SharedFile>>> m_reading;   // lists being read on a worker thread
    quint64 m_readings = 0;
    bool m_stopped = false;
    std::shared_ptr<std::atomic<int>> m_readsRunning = std::make_shared<std::atomic<int>>(0);
    int m_stepFiles = 250;
    mutable qint64 m_pluginCalls = 0;
    int m_largestStep = 0;
    int m_countsStarted = 0;
};

} // namespace mx

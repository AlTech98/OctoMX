// SPDX-License-Identifier: GPL-3.0-or-later
// [pubview] where a shared file is really published, per network (publish_view.h)
#include "core/publish_view.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QFutureWatcher>
#include <QtCore/QTimer>
#include <algorithm>

#include "core/library.h"
#include "core/network_manager.h"
#include "mx/settings_keys.h"

namespace mx {

PublishView::PublishView(NetworkManager *net, Library *library, QObject *parent)
    : QObject(parent), m_net(net), m_library(library)
{
    // a plain pointer on the worker thread (a QPointer may only be read on the thread that deletes its object):
    // ~Library calls stop() first, which waits for this call to return
    Library *lib = library;
    m_list = [lib](const QString &folder) { return lib ? lib->files(folder) : QList<SharedFile>(); };   // thread-safe
    m_find = [this](const QString &path, SharedFile *out) { return m_library && m_library->sharedFileAt(path, out); };
}

PublishView::~PublishView() { stop(); }

void PublishView::stop()
{
    m_stopped = true;
    for (QFuture<QList<SharedFile>> &f : m_reading)
        f.waitForFinished();
    m_reading.clear();
    for (Count &c : m_counts) {
        c.running = false;
        c.files.clear();
        c.gates.clear();
    }
}

// The core's part, once per network for a whole call or count: what holds for every file alike
QList<PublishView::Gate> PublishView::gates() const
{
    QList<Gate> out;
    if (!m_net)
        return out;
    Settings *st = m_net->settings();
    for (NetworkPlugin *p : m_net->plugins()) {
        const Net n = p->net();
        if (n == Net::Unknown || !(p->capabilities() & NetworkPlugin::CanServe))
            continue;
        Gate g;
        g.plugin = p;
        if (!m_net->isEnabled(n)) {
            g.state = PublishState::Off;
            g.reason = PublishReason::NetworkOff;
        } else if (!m_net->blockedReason(n).isEmpty()) {
            g.state = PublishState::Off;
            g.reason = PublishReason::NetworkBlocked;
        } else if (!m_net->isRunning(n) || p->status().state != ConnState::Connected) {
            g.state = PublishState::Off;
            g.reason = PublishReason::NotConnected;
        } else if (n == Net::Overlay && st && st->s(keys::i2p::OverlayMode) == QLatin1String("only")) {
            g.state = PublishState::NotPossible;   // shares nothing there (OverlayPlugin::applyShared)
            g.reason = PublishReason::I2pOnly;
        }
        out << g;
    }
    std::sort(out.begin(), out.end(), [](const Gate &a, const Gate &b) { return int(a.plugin->net()) < int(b.plugin->net()); });
    return out;
}

PublishInfo PublishView::infoFor(const Gate &g, const SharedFile &f) const
{
    const Net n = g.plugin->net();   // callers skip a gate whose plugin is gone
    if (g.state != PublishState::NotKnown)
        return PublishInfo::make(n, g.state, g.reason);
    if (f.netsOff & FolderNets::bit(n)) {   // [net-611] before anything the network could say: it is never asked
        PublishInfo i = PublishInfo::make(n, PublishState::Off, PublishReason::FolderNetOff);
        if (m_library) {   // the folder whose choice it is; D4: a copy of the same file that is offered there, if any
            i.args << m_library->netSetAt(f.path, n);
            SharedFile other;
            if (f.hashed && m_library->findByHashFor(f.hashes, &other, FolderNets::bit(n)) && other.path != f.path)
                i.args << other.path;
        }
        return i;
    }
    if (!f.hashed)
        return PublishInfo::make(n, PublishState::Waiting, PublishReason::NotHashed);
    if (f.size <= 0 || f.name.isEmpty())
        return PublishInfo::make(n, PublishState::NotPossible, PublishReason::EmptyFile);
    if ((n == Net::ED2K || n == Net::Kad) && f.hashes.ed2k.size() != 16)
        return PublishInfo::make(n, PublishState::NotPossible, PublishReason::NoEd2kHash);
    ++m_pluginCalls;
    PublishInfo i = g.plugin->publishInfo(f);
    i.net = n;   // a plugin may leave it unset
    return i;
}

QList<PublishInfo> PublishView::forFile(const SharedFile &f) const
{
    QList<PublishInfo> out;
    for (const Gate &g : gates())
        if (g.plugin)
            out << infoFor(g, f);
    return out;
}

// [pubview] a path as the library spells its shared files (library.cpp normPath): absolute, '/' separators, no "."
// or ".." parts, on Windows with the drive. Only the spelling is changed: the disk is not asked. Letter case stays
// as given (the share list's own case is needed on Windows and macOS too)
static QString spelled(const QString &path)
{
    return path.isEmpty() ? path : QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(path).absoluteFilePath()));
}

QList<PublishInfo> PublishView::forPath(const QString &path) const
{
    SharedFile f;
    if (!m_find || !m_find(spelled(path), &f))
        return {};
    return forFile(f);
}

static QString countKey(const QString &folder)   // empty: every file
{
    return spelled(folder);
}

QDateTime PublishView::countedAt(const QString &folder) const
{
    return m_counts.value(countKey(folder)).done;
}

QList<PublishTotals> PublishView::totals(const QString &folder)
{
    const QString key = countKey(folder);
    Count &c = m_counts[key];
    if (!m_stopped && !c.running && (!c.done.isValid() || c.done.msecsTo(QDateTime::currentDateTimeUtc()) > kFreshMs))
        startCount(key);
    return c.result;
}

void PublishView::startCount(const QString &key)
{
    Count &c = m_counts[key];
    c.running = true;
    ++m_countsStarted;
    const Lister list = m_list;
    // the folder's files from the library's lock on a worker thread: no pass over them here
    auto *w = new QFutureWatcher<QList<SharedFile>>(this);
    const quint64 reading = ++m_readings;
    connect(w, &QFutureWatcher<QList<SharedFile>>::finished, this, [this, w, key, reading] {
        w->deleteLater();
        m_reading.remove(reading);
        auto it = m_counts.find(key);
        if (m_stopped || it == m_counts.end())
            return;
        it->files = w->result();
        it->next = 0;
        it->gates = gates();
        it->sums.clear();
        for (const Gate &g : std::as_const(it->gates)) {
            if (!g.plugin)
                continue;
            PublishTotals t;
            t.net = g.plugin->net();
            it->sums.insert(int(t.net), t);
        }
        QTimer::singleShot(0, this, [this, key] { step(key); });
    });
    m_readsRunning->fetch_add(1);
    const QFuture<QList<SharedFile>> f = QtConcurrent::run([list, key, running = m_readsRunning] {
        QList<SharedFile> l = list ? list(key) : QList<SharedFile>();
        running->fetch_sub(1);
        return l;
    });
    m_reading.insert(reading, f);
    w->setFuture(f);
}

void PublishView::step(const QString &key)
{
    auto it = m_counts.find(key);
    if (m_stopped || it == m_counts.end() || !it->running)
        return;
    Count &c = *it;
    const int end = qMin(int(c.files.size()), c.next + m_stepFiles);
    m_largestStep = qMax(m_largestStep, end - c.next);
    for (int i = c.next; i < end; ++i) {
        const SharedFile &f = c.files.at(i);
        for (const Gate &g : std::as_const(c.gates)) {
            if (!g.plugin)
                continue;
            PublishTotals &t = c.sums[int(g.plugin->net())];
            ++t.files;
            const PublishInfo i = infoFor(g, f);
            ++t.byState[int(i.state)];
            if (i.state == PublishState::Waiting && i.reason == PublishReason::NotHashed)
                ++t.notHashed;
        }
    }
    c.next = end;
    if (c.next < c.files.size()) {
        QTimer::singleShot(0, this, [this, key] { step(key); });
        return;
    }
    c.result.clear();
    for (const Gate &g : std::as_const(c.gates))
        if (g.plugin)
            c.result << c.sums.value(int(g.plugin->net()));
    c.files.clear();
    c.gates.clear();
    c.running = false;
    c.done = QDateTime::currentDateTimeUtc();
    emit totalsReady(key);
}

} // namespace mx

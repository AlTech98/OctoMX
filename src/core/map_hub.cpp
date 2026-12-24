// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/map_hub.h"

#include "core/log.h"

#include <QtCore/QDateTime>

namespace mx {

MapHub::MapHub(QObject *parent) : QObject(parent)
{
    m_tick.setInterval(1000);
    connect(&m_tick, &QTimer::timeout, this, &MapHub::tick);
    m_counters.setInterval(10000);
    connect(&m_counters, &QTimer::timeout, this, [this] { noteCounters(QDateTime::currentMSecsSinceEpoch()); });
}

void MapHub::addSource(Net n, const Source &s)
{
    if (!m_sources.contains(n)) m_order << n;
    m_sources[n].source = s;
    if (!m_counters.isActive()) m_counters.start();
}

void MapHub::watch(const QSet<Net> &nets)
{
    QSet<Net> want;
    for (Net n : nets)
        if (m_sources.contains(n)) want.insert(n);
    if (want == m_watched) return;
    const QSet<Net> before = m_watched;
    m_watched = want;
    for (Net n : before)
        if (!want.contains(n) && m_sources[n].source.setWatched) m_sources[n].source.setWatched(false);
    for (Net n : std::as_const(want)) {
        if (before.contains(n)) continue;
        State &s = m_sources[n];
        s.skip = 0;
        if (s.source.setWatched) s.source.setWatched(true);
        read(n, s);
    }
    if (m_watched.isEmpty()) m_tick.stop();
    else if (!m_tick.isActive()) m_tick.start();
}

void MapHub::readNow(Net n)
{
    if (m_watched.contains(n)) read(n, m_sources[n]);
}

void MapHub::tick()
{
    const QSet<Net> now = m_watched;   // a slot of changed() may change it
    for (Net n : now) {
        State &s = m_sources[n];
        if (s.slow && ++s.skip < kSlowEvery) continue;
        s.skip = 0;
        read(n, s);
    }
}

void MapHub::read(Net n, State &s)
{
    NetworkMap fresh;
    if (s.source.running && s.source.running()) {
        QElapsedTimer t;
        t.start();
        fresh = s.source.read();
        if (t.elapsed() > kSlowMs && !s.slow) {
            s.slow = true;
            qCInfo(lcNet).noquote() << "the map of" << (n == Net::Unknown ? QStringLiteral("I2P") : netName(n))
                                    << "takes" << t.elapsed() << "ms: read every" << kSlowEvery << "seconds";
        }
    }
    fresh.net = n;
    fresh.taken = QDateTime::currentMSecsSinceEpoch();
    const bool differs = fresh != s.last;
    s.last = fresh;
    if (differs) emit changed(n);
}

void MapHub::noteCounters(qint64 now)
{
    for (auto it = m_sources.begin(); it != m_sources.end(); ++it) {
        State &s = it.value();
        const bool on = s.source.running && s.source.running();
        const QList<MapCounter> list = on && s.source.counters ? s.source.counters() : QList<MapCounter>();
        if (!on) s.sums.clear();
        if (s.length == 0 && list.isEmpty()) continue;   // nothing was ever counted
        if (s.length == 0) s.from = now;
        for (const MapCounter &c : list) {
            QList<qint64> &v = s.values[c.name];
            while (v.size() < s.length) v << -1;         // a counter that is new now
            if (c.level) {
                v << c.value;
            } else {
                const auto last = s.sums.constFind(c.name);
                v << (last == s.sums.constEnd() ? 0 : qMax<qint64>(0, c.value - last.value()));
                s.sums[c.name] = c.value;
            }
        }
        ++s.length;
        for (QList<qint64> &v : s.values)
            if (v.size() < s.length) v << -1;            // the network is off, or says nothing of this one
        if (s.length > kHistory) {
            for (QList<qint64> &v : s.values) v.removeFirst();
            --s.length;
            s.from += m_counters.interval();
        }
    }
}

MapHistory MapHub::history(Net n) const
{
    MapHistory h;
    const auto it = m_sources.constFind(n);
    if (it == m_sources.constEnd()) return h;
    h.from = it->from;
    h.stepMs = m_counters.interval();
    h.values = it->values;
    return h;
}

} // namespace mx

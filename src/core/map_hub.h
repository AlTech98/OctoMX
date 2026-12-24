// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Reads the networks' maps for the Networks page (docs/designs/network-maps/shared-design.md).
//
// * A map is read only while somebody watches it, once a second; changed() only when something changed. A network whose
//   read takes longer than kSlowMs is read every 5 seconds from then on.
// * The counters of every running network are noted every 10 seconds for the last hour, so a chart is full when it opens.
// Everything runs on the main thread and in memory: nothing is written to the disk, the log gets no content of a map.
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtCore/QSet>
#include <QtCore/QTimer>

#include <functional>

#include "mx/network_map.h"

namespace mx {

class MapHub : public QObject {
    Q_OBJECT
public:
    static constexpr int kSlowMs = 20;
    static constexpr int kSlowEvery = 5;       // reads of a slow network: every 5th tick
    static constexpr int kHistory = 360;       // values of 10 seconds: one hour

    // where one map comes from (a plugin, or I2P)
    struct Source {
        std::function<bool()> running;
        std::function<void(bool)> setWatched;
        std::function<NetworkMap()> read;
        std::function<QList<MapCounter>()> counters;
    };

    explicit MapHub(QObject *parent = nullptr);
    void addSource(Net n, const Source &s);
    QList<Net> maps() const { return m_order; }
    void watch(const QSet<Net> &nets);         // instead of those named before
    QSet<Net> watched() const { return m_watched; }
    NetworkMap map(Net n) const { return m_sources.value(n).last; }
    MapHistory history(Net n) const;
    void readNow(Net n);                       // a plugin whose map comes later (NetworkPlugin::mapReady)

    void tick();                               // once a second while something is watched (tests call it)
    void noteCounters(qint64 now);             // every 10 seconds (tests call it)

signals:
    void changed(mx::Net n);

private:
    struct State {
        Source source;
        NetworkMap last;
        bool slow = false;
        int skip = 0;
        qint64 from = 0;                       // history
        QMap<QString, QList<qint64>> values;
        QHash<QString, qint64> sums;           // the last sum of a counter that is no level
        int length = 0;
    };
    void read(Net n, State &s);
    QHash<Net, State> m_sources;
    QList<Net> m_order;
    QSet<Net> m_watched;
    QTimer m_tick, m_counters;
};

} // namespace mx

// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX web module: [maps-1] what the map of the Networks page needs to be noted while it happens (private). In memory
// only: nothing of it goes to the disk or to the log, and nothing here sends a request.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QList>

#include "mx/maps/web_map.h"
#include "mx/network_map.h"

namespace mx::web {

class HitMerger;

// How often an index answered and failed in the last day, in fields of 30 minutes.
class DayFields {
public:
    void note(bool ok, qint64 now);
    // the fields of the day that ends with the field of `now`, the oldest first
    QByteArray answered(qint64 now) const { return window(m_ok, now); }
    QByteArray failed(qint64 now) const { return window(m_bad, now); }

private:
    QByteArray window(const QByteArray &from, qint64 now) const;
    qint64 m_last = -1;          // the number of the newest field (webmap::fieldOf)
    QByteArray m_ok = QByteArray(webmap::kFields, '\0'), m_bad = QByteArray(webmap::kFields, '\0');   // ending with m_last
};

// The user's last searches, the newest first (kMapUserRuns of them).
class SearchLog {
public:
    void begin(const MapRun &run);
    void forget() { m_runs.clear(); }          // also those that still run: nothing more is noted of them
    const QList<MapRun> &runs() const { return m_runs; }
    MapRun *run(quint32 searchId);
    MapStep *step(quint32 searchId, const QString &index);
    QList<MapRun> &all() { return m_runs; }

private:
    QList<MapRun> m_runs;
};

// results, only here, also elsewhere: from the merged results of a search
void countResults(const HitMerger &merger, MapRun *run);

} // namespace mx::web

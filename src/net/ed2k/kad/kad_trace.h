// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The path of one lookup for the map of the Kad tab (docs/designs/network-maps/kad.md): who named whom, who was
// asked and answered, and when. A Lookup without one records nothing. In memory only.
#pragma once

#include "kad_wire.h"

#include "mx/network_map.h"

#include <QtCore/QHash>
#include <functional>

namespace mx::ed2k::kad {

class LookupTrace {
public:
    // now: ms since 1970
    LookupTrace(const KadId &target, std::function<qint64()> now) : m_target(target), m_now(std::move(now)) {}
    void heard(const KadPeer &p, const KadId &from);   // `from` named it (only the first one counts)
    void asked(const KadPeer &p);                      // not heard of before: it came from our own table
    void answered(const KadId &id);
    void reached(const KadId &id);                     // the search or store request itself went to it
    void addResults(const KadId &id, int n);
    int results() const { return m_results; }
    int leftOut() const { return m_leftOut; }
    // over: no answer is waited for any more
    QList<mx::MapStep> steps(bool over) const;

private:
    mx::MapStep *step(const KadId &id);
    mx::MapStep *add(const KadPeer &p);
    KadId m_target;
    std::function<qint64()> m_now;
    QList<mx::MapStep> m_steps;
    QHash<KadId, int> m_at;                            // index in m_steps
    int m_results = 0, m_leftOut = 0;
};

} // namespace mx::ed2k::kad

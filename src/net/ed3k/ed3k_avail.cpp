// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_avail.h"

#include <algorithm>

namespace mx::ed3k {

Availability::Took Availability::add(const QByteArray &root, const QByteArray &publisher, quint64 expires,
                                     const QByteArray &body, quint32 sources, quint32 partial, const QByteArray &node,
                                     quint32 sites)
{
    const auto known = m_files.find(root);
    const bool newPublisher = known == m_files.end() || !known->byPublisher.contains(publisher);
    if (newPublisher && m_publishers >= m_max) {
        ++m_over;
        return Took::Over;
    }
    File &f = m_files[root];
    if (!node.isEmpty() && sites > 0 && (f.sitesByNode.contains(node) || f.sitesByNode.size() < kMaxNodesPerFile))
        f.sitesByNode[node] = qMax(f.sitesByNode.value(node), sites);
    const Rec r{expires, body, sources, partial};
    if (newPublisher) {
        f.byPublisher.insert(publisher, r);
        ++m_publishers;
        return Took::New;
    }
    Rec &held = f.byPublisher[publisher];
    // 10.3: the newer record of a publisher: later `expires`, on a tie the lower body
    if (expires > held.expires || (expires == held.expires && body < held.body)) {
        held = r;
        return Took::Newer;
    }
    ++m_duplicates;
    return Took::Duplicate;
}

Availability::Count Availability::of(const QByteArray &root) const
{
    Count c;
    const auto it = m_files.constFind(root);
    if (it == m_files.constEnd()) return c;
    quint32 complete = 0, partial = 0, ownSources = 0, ownPartial = 0;
    for (const Rec &r : it->byPublisher) {
        // a record with neither count (older publishers) is its publisher holding the file complete
        if (r.sources > 0 || r.partial == 0) ++complete;
        else ++partial;
        ownSources = qMax(ownSources, r.sources);
        ownPartial = qMax(ownPartial, r.partial);
    }
    // sites: the second highest value of the answering nodes, so that no one node alone sets it above 1
    QList<quint32> s = it->sitesByNode.values();
    std::sort(s.begin(), s.end(), std::greater<quint32>());
    const quint32 sites = s.size() >= 2 ? s.at(1) : (s.size() == 1 ? qMin<quint32>(s.at(0), 1) : 0);
    c.complete = int(qMin(kMaxCount, std::max({complete, ownSources, sites})));
    c.partial = int(qMin(kMaxCount, std::max(partial, ownPartial)));
    c.publishers = int(it->byPublisher.size());
    return c;
}

} // namespace mx::ed3k

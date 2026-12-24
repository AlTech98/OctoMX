// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the Kad tab (mx/maps/kad_map.h, docs/designs/network-maps/kad.md): the routing table and the
// lookups, read from memory. Nothing here sends a packet.
#include "kad_node.h"
#include "kad_plugin.h"
#include "kad_trace.h"

#include "mx/maps/kad_map.h"

#include <QtCore/QSet>
#include <QtCore/QtEndian>
#include <algorithm>

namespace mx::ed2k::kad {

namespace km = mx::kadmap;

static_assert(int(LookupType::Node) == km::LookAround && int(LookupType::NodeComplete) == km::LookAroundSelf
              && int(LookupType::File) == km::FindSources && int(LookupType::Keyword) == km::Search
              && int(LookupType::StoreFile) == km::PublishFile && int(LookupType::StoreKeyword) == km::PublishWord
              && int(LookupType::FindBuddy) == km::FindBuddy && int(LookupType::FindSource) == km::FindSource
              && int(LookupType::NodeFwCheckUdp) == km::FirewallTest);

static QString addressOf(quint32 ip, quint16 port)   // as servers() writes it: one row
{
    return QStringLiteral("%1:%2").arg(kadIpToString(ip), QString::number(port));
}

static QByteArray placeOf(const KadId &distance)
{
    QByteArray b(8, Qt::Uninitialized);
    qToBigEndian(distance.chunk(0), b.data());
    qToBigEndian(distance.chunk(1), b.data() + 4);
    return b;
}

// ---------------------------------------------------------------- the path of a lookup
mx::MapStep *LookupTrace::step(const KadId &id)
{
    const auto it = m_at.constFind(id);
    return it == m_at.cend() ? nullptr : &m_steps[it.value()];
}

mx::MapStep *LookupTrace::add(const KadPeer &p)
{
    if (m_steps.size() >= mx::kMapMaxSteps) { ++m_leftOut; return nullptr; }
    mx::MapStep s;
    s.node = addressOf(p.ip, p.udpPort);
    s.heardOf = m_now();
    s.place = placeOf(p.id ^ m_target);
    s.extra.insert(km::kVersion, int(p.version));
    m_at.insert(p.id, int(m_steps.size()));
    m_steps.append(s);
    return &m_steps.last();
}

void LookupTrace::heard(const KadPeer &p, const KadId &from)
{
    if (m_at.contains(p.id)) return;
    const mx::MapStep *f = step(from);
    const QString by = f ? f->node : QString();
    if (mx::MapStep *s = add(p)) s->from = by;
}

void LookupTrace::asked(const KadPeer &p)
{
    mx::MapStep *s = step(p.id);
    if (!s) s = add(p);
    if (s && !s->asked) s->asked = m_now();
}

void LookupTrace::answered(const KadId &id)
{
    if (mx::MapStep *s = step(id); s && !s->answered) s->answered = m_now();
}

void LookupTrace::reached(const KadId &id)
{
    if (mx::MapStep *s = step(id); s && !s->extra.contains(km::kReached)) s->extra.insert(km::kReached, m_now());
}

void LookupTrace::addResults(const KadId &id, int n)
{
    if (n <= 0) return;
    m_results += n;
    if (mx::MapStep *s = step(id)) s->results += n;
}

QList<mx::MapStep> LookupTrace::steps(bool over) const
{
    QList<mx::MapStep> out = m_steps;
    const qint64 now = m_now();
    for (mx::MapStep &s : out)
        s.state = s.results > 0 ? km::GaveResults : s.answered ? km::Answered : !s.asked ? km::HeardOf
                : over || now - s.asked > km::kSilentMs ? km::Silent : km::Asked;
    return out;
}

// ---------------------------------------------------------------- the lookups of the node
static bool newest(const mx::MapRun &a, const mx::MapRun &b) { return a.id.toUInt() > b.id.toUInt(); }

void KadNode::traceStart(Lookup *l)
{
    // the lookup's own clock: whole seconds of the wall clock at its start, then the monotonic one
    const qint64 base = m_host->kadNowSecs() * 1000 - m_host->kadNowMs();
    l->startedMs = base + m_host->kadNowMs();
    if (l->type() != LookupType::Keyword && !m_mapWatched) return;   // the user's searches always
    l->trace = std::make_shared<LookupTrace>(l->target(), [h = m_host, base] { return base + h->kadNowMs(); });
}

mx::MapRun KadNode::mapRun(const Lookup &l, qint64 ended) const
{
    mx::MapRun r;
    r.id = QString::number(l.id());
    r.kind = int(l.type());
    r.subject = mx::mapText(l.name);
    r.target = l.target().toHash();
    r.started = l.startedMs;
    r.ended = ended;
    r.asked = l.requestsSent();
    r.results = -1;
    switch (l.type()) {
    case LookupType::Node: r.answered = l.answered() ? 1 : 0; break;
    case LookupType::NodeFwCheckUdp: r.answered = l.answers(); break;
    case LookupType::NodeComplete: r.answered = l.responses(); break;
    case LookupType::FindBuddy:   // its answers() are the nodes asked; offers are only counted by a trace
        r.answered = l.responses();
        if (l.trace) r.results = l.trace->results();
        break;
    default:
        r.answered = l.responses();
        r.results = l.answers();
    }
    if (l.trace) {
        r.steps = l.trace->steps(ended > 0);
        r.stepsLeftOut = l.trace->leftOut();
    }
    return r;
}

void KadNode::traceEnd(const Lookup &l)
{
    if (!l.trace) return;
    const bool user = l.type() == LookupType::Keyword;
    QList<mx::MapRun> &runs = user ? m_mapUserRuns : m_mapOwnRuns;
    runs.prepend(mapRun(l, qMax(l.startedMs + 1, m_host->kadNowSecs() * 1000)));
    std::sort(runs.begin(), runs.end(), newest);   // several end in one tick, in no order: the oldest goes
    while (runs.size() > (user ? mx::kMapUserRuns : mx::kMapOwnRuns)) runs.removeLast();
}

void KadNode::traceStop()
{
    for (const Lookup *l : std::as_const(m_lookups)) traceEnd(*l);
    m_mapOwnRuns.clear();
}

void KadNode::traceBuddyOffer(quint32 ip, quint16 port)
{
    for (Lookup *l : std::as_const(m_lookups))
        if (l->type() == LookupType::FindBuddy && l->trace)
            if (const KadPeer *p = l->triedPeerByIp(ip, port)) l->trace->addResults(p->id, 1);
}

void KadNode::setMapWatched(bool on)
{
    m_mapWatched = on;
    if (on) return;
    m_mapOwnRuns.clear();
    for (Lookup *l : std::as_const(m_lookups)) if (l->type() != LookupType::Keyword) l->trace.reset();
}

void KadNode::forgetMapRuns()
{
    m_mapUserRuns.clear();
    for (Lookup *l : std::as_const(m_lookups)) if (l->type() == LookupType::Keyword) l->trace.reset();
}

// ---------------------------------------------------------------- the map
mx::NetworkMap KadNode::networkMap() const
{
    mx::NetworkMap map;
    map.net = mx::Net::Kad;
    if (!m_running || !m_routing) return map;
    // the contacts, the closest first
    QList<const Contact *> all = m_routing->all();
    std::sort(all.begin(), all.end(), [](const Contact *a, const Contact *b) { return a->distance < b->distance; });
    map.nodes.reserve(qMin<qsizetype>(all.size(), mx::kMapMaxNodes));
    QSet<QString> ids;
    for (const Contact *c : std::as_const(all)) {
        if (map.nodes.size() >= mx::kMapMaxNodes) { ++map.nodesLeftOut; continue; }
        mx::MapNode n;
        n.id = n.address = addressOf(c->ip, c->udpPort);
        if (ids.contains(n.id)) continue;   // two IDs at one address: the closer one (only with kad/allowSameIp)
        ids.insert(n.id);
        n.state = qBound(0, c->type, km::ContactStates - 1);
        n.transport = QStringLiteral("udp");
        n.since = c->created * 1000;
        n.heard = c->heard * 1000;
        n.place = placeOf(c->distance);
        n.extra = {{km::kId, c->id.toHex()}, {km::kVersion, int(c->version)}, {km::kTcpPort, int(c->tcpPort)}, {km::kVerified, c->ipVerified}};
        map.nodes.append(n);
    }
    // the zones: counted from the whole table
    QList<km::Zone> zones;
    for (const RoutingTable::ZoneInfo &i : m_routing->zones()) {
        km::Zone z;
        z.level = i.level;
        z.prefix = i.prefix;
        z.nextLookup = i.nextLookup * 1000;
        for (const Contact *c : i.contacts) ++z.contacts[qBound(0, c->type, km::ContactStates - 1)];
        zones.append(z);
    }
    // the lookups: those that run, then those that ended
    QList<mx::MapRun> user, own;
    for (const Lookup *l : std::as_const(m_lookups)) (l->type() == LookupType::Keyword ? user : own).append(mapRun(*l, 0));
    const auto take = [&](QList<mx::MapRun> &running, const QList<mx::MapRun> &ended, int max) {
        std::sort(running.begin(), running.end(), newest);
        map.runs += (running + ended).mid(0, max);
    };
    take(user, m_mapUserRuns, mx::kMapUserRuns);
    take(own, m_mapOwnRuns, mx::kMapOwnRuns);
    std::sort(map.runs.begin(), map.runs.end(), newest);

    const quint32 tolerance = m_cfg.searchTolerance;
    map.figures = {{km::kUsers, connected() ? estimatedUsers() : 0u},
                   {km::kStored, m_index.keywordEntries() + m_index.sourceEntries()},
                   {km::kLookups, int(m_lookups.size())},
                   {km::kReachBits, tolerance <= 1 ? 32 : int(qCountLeadingZeroBits(tolerance - 1))},
                   {km::kZones, km::zonesToVariant(zones)}};
    return map;
}

void KadPlugin::setMapWatched(bool on)
{
    m_mapWatched = on;   // the node is made at the first start
    if (m_node) m_node->setMapWatched(on);
}

mx::NetworkMap KadPlugin::networkMap() const { return m_started && m_node ? m_node->networkMap() : mx::NetworkMap(); }

void KadPlugin::forgetMapRuns()
{
    if (m_node) m_node->forgetMapRuns();
}

} // namespace mx::ed2k::kad

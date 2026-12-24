// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the Rats network (docs/designs/network-maps/rats.md): who is linked, and who answered the last
// searches, how fast and with what. Read from memory; nothing is sent and nothing is written.
#include "rats_search_plugin.h"

#include "ovl_util.h"

#include "mx/maps/rats_map.h"

namespace mx::ovl {

namespace {
constexpr int kAnswerTimes = 5;   // the searches a peer's time is the average of

int stepState(const MapStep &s, bool ended)
{
    if (s.results > 0 || s.extra.contains(ratsmap::kOverLimit)) return ratsmap::GaveResults;
    if (s.extra.contains(ratsmap::kRepeated)) return ratsmap::NothingNew;
    return ended ? ratsmap::GaveNothing : ratsmap::Waiting;
}

void addOne(QVariantMap *m, const QString &key) { (*m)[key] = m->value(key).toInt() + 1; }

// "2.0.31" is what the real program sends; another one says its name too ("OctoMX 6.13")
QString programOf(const QString &version, const QString &agent)
{
    if (version.isEmpty()) return mapText(agent);
    return mapText(version.at(0).isDigit() ? QStringLiteral("Rats Search ") + version : version);
}
} // namespace

// ------------------------------------------------------------------------------ the hooks of a search

RatsSearchPlugin::MapSearch *RatsSearchPlugin::mapSearch(quint32 qid)
{
    for (MapSearch &m : m_mapSearches)
        if (m.qid == qid && m.run.ended == 0) return &m;
    return nullptr;   // the user cleared the history while the search runs
}

void RatsSearchPlugin::mapStarted(const ActiveSearch &s)
{
    mapEnded(s.q.id);   // the same search again
    MapSearch m;
    m.qid = s.q.id;
    m.run.id = QStringLiteral("%1-%2").arg(s.q.id).arg(++m_mapSerial);
    m.run.subject = s.text;
    m.run.started = nowMs() - s.started.elapsed();
    m_mapSearches.prepend(m);
    while (m_mapSearches.size() > kMapUserRuns) m_mapSearches.removeLast();
}

void RatsSearchPlugin::mapAsked(const QString &peerId, const ActiveSearch &s)
{
    MapSearch *m = mapSearch(s.q.id);
    if (!m) return;
    const qint64 now = m->run.started + s.started.elapsed();
    const auto at = m->at.constFind(peerId);
    if (at != m->at.constEnd()) {
        // asked again: over a new link its time starts again; after a changed route it goes on (the first request may
        // have arrived)
        MapStep &step = m->run.steps[at.value()];
        const auto p = m_peers.constFind(peerId);
        if (step.answered == 0 && p != m_peers.constEnd() && p->connectedMs > step.asked) step.asked = now;
        return;
    }
    if (m->run.steps.size() >= kMapMaxSteps) {
        ++m->run.stepsLeftOut;
        return;
    }
    MapStep step;
    step.node = peerId;
    step.state = ratsmap::Waiting;
    step.asked = now;
    step.place = QByteArray::fromHex(peerId.left(16).toLatin1());
    m->at.insert(peerId, int(m->run.steps.size()));
    m->run.steps << step;
    ++m->run.asked;
}

// a result that matched this search, before the search takes it or finds that it has it already
void RatsSearchPlugin::mapAnswer(const QString &peerId, const ActiveSearch &s, const QByteArray &btih)
{
    MapSearch *m = mapSearch(s.q.id);
    if (!m) return;
    const auto at = m->at.constFind(peerId);
    if (at == m->at.constEnd()) return;
    MapStep &step = m->run.steps[at.value()];
    if (step.answered == 0) {
        step.answered = qMax(step.asked, m->run.started + s.started.elapsed());
        ++m->run.answered;
        const auto p = m_peers.find(peerId);
        if (p != m_peers.end()) {
            p->answerTimes << int(qMin<qint64>(step.answered - step.asked, 3600000));
            if (p->answerTimes.size() > kAnswerTimes) p->answerTimes.removeFirst();
        }
    }
    const bool known = s.seen.contains(btih);
    if (!known && s.emitted + s.pending.size() >= s.q.maxResults) {
        addOne(&step.extra, ratsmap::kOverLimit);
    } else {
        // every peer is asked twice (names and files) and may bring a torrent for both: counted once
        QSet<QByteArray> &counted = m->counted[peerId];
        if (counted.contains(btih)) return;
        counted.insert(btih);   // at most what the search took
        if (known) {
            addOne(&step.extra, ratsmap::kRepeated);
        } else {
            ++step.results;
            ++m->run.results;
        }
    }
    step.state = stepState(step, false);
}

void RatsSearchPlugin::mapEnded(quint32 qid)
{
    MapSearch *m = mapSearch(qid);
    if (!m) return;
    m->run.ended = qMax(nowMs(), m->run.started + 1);
    for (MapStep &s : m->run.steps) s.state = stepState(s, true);
    m->at.clear();
    m->counted.clear();
}

void RatsSearchPlugin::forgetMapRuns() { m_mapSearches.clear(); }

// ------------------------------------------------------------------------------------------- the map

NetworkMap RatsSearchPlugin::networkMap() const
{
    NetworkMap map;
    map.net = Net::Rats;
    map.taken = nowMs();
    if (!m_running || !m_node) return map;
    for (const MapSearch &m : m_mapSearches) map.runs << m.run;
    QHash<QString, const MapStep *> last;
    if (!map.runs.isEmpty())
        for (const MapStep &s : std::as_const(map.runs.first().steps)) last.insert(s.node, &s);

    bool inbound = false;
    for (const RatsPeer &p : m_node->peers()) {
        inbound = inbound || (p.inbound && p.transport != QLatin1String("relay"));
        if (map.nodes.size() >= kMapMaxNodes) {
            ++map.nodesLeftOut;
            continue;
        }
        MapNode n;
        n.id = p.id;
        n.kind = ratsmap::Peer;
        n.address = p.address;
        n.transport = p.transport;
        n.inbound = p.inbound;
        n.place = QByteArray::fromHex(p.id.left(16).toLatin1());
        const auto it = m_peers.constFind(p.id);
        n.name = programOf(it != m_peers.constEnd() ? it->version : QString(), p.agent);
        if (it != m_peers.constEnd()) {
            n.since = it->connectedMs;
            n.size = qMax<qint64>(-1, it->torrents);
            if (it->files >= 0) n.extra.insert(ratsmap::kFiles, it->files);
            n.extra.insert(ratsmap::kGotInfo, it->gotInfo);
            if (!it->answerTimes.isEmpty()) {
                qint64 sum = 0;
                for (const int ms : it->answerTimes) sum += ms;
                n.answerMs = int(sum / it->answerTimes.size());
            }
        }
        if (const MapStep *s = last.value(p.id)) {
            n.state = s->state;
            if (s->results > 0) n.extra.insert(ratsmap::kNew, s->results);
            for (const QString &k : {ratsmap::kRepeated, ratsmap::kOverLimit})
                if (s->extra.contains(k)) n.extra.insert(k, s->extra.value(k));
        }
        map.nodes << n;
    }
    if (m_dht && m_node->dhtPort() > 0) map.figures.insert(ratsmap::kDhtNodes, m_node->dhtNodes());
    if (m_cfg.maxPeers > 0) map.figures.insert(ratsmap::kMaxLinks, m_cfg.maxPeers);
    if (inbound || m_lastStatus.firewalled) map.figures.insert(ratsmap::kReachable, inbound);
    return map;
}

} // namespace mx::ovl

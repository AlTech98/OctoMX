// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The network map of Gnutella (docs/designs/network-maps/gnutella.md). Read from memory: no packet, no file.
#include "gnut_map.h"
#include "gnut_plugin_impl.h"

#include <QtCore/QtAlgorithms>

namespace mx::gnut {

using namespace mx::gnutmap;

gnutmap::Message MessageCounts::kindOf(quint8 type)
{
    switch (type) {
    case MsgQuery: return Query;
    case MsgQueryHit: return gnutmap::QueryHit;
    case MsgPush: return Push;
    case MsgPing:
    case MsgPong: return PingPong;
    case MsgQrp: return SearchTable;
    default: return Other;   // vendor messages, bye, unknown ones
    }
}

// ------------------------------------------------------------------------------------------------ who answered

MapSearches::One *MapSearches::find(quint32 id)
{
    for (One &o : m_list)
        if (o.id == id) return &o;
    return nullptr;
}

void MapSearches::started(quint32 id, const QString &words, qint64 now)
{
    One o;
    o.id = id;
    o.run.id = QString::number(id);
    o.run.subject = mx::mapText(words.simplified());
    o.run.started = now;
    m_list.prepend(o);
    while (m_list.size() > mx::kMapUserRuns) m_list.removeLast();
}

void MapSearches::asked(quint32 id, int ultrapeers)
{
    if (One *o = find(id)) o->run.asked = ultrapeers;
}

void MapSearches::ended(quint32 id, qint64 now)
{
    if (One *o = find(id); o && !o->run.ended) o->run.ended = now;
}

void MapSearches::answered(quint32 id, const Answer &a, qint64 now)
{
    One *o = find(id);
    if (!o) return;                          // the history was cleared, or five newer searches came
    const int hops = qBound(0, a.hops, kFarthest);
    int at = o->at.value(a.user, -2);
    if (at == -2) {
        if (o->at.size() >= kMaxUsers) return;
        at = o->run.steps.size() < mx::kMapMaxSteps ? int(o->run.steps.size()) : -1;
        o->at.insert(a.user, at);
        ++o->run.answered;
        if (at < 0) {
            ++o->run.stepsLeftOut;
            return;
        }
        mx::MapStep s;
        s.node = a.user;
        s.from = a.from;
        s.answered = now;
        s.extra.insert(xHops, hops);
        o->run.steps << s;
    }
    if (at < 0) return;
    mx::MapStep &s = o->run.steps[at];
    if (hops < s.extra.value(xHops).toInt()) {
        s.extra.insert(xHops, hops);
        s.from = a.from;
    }
    s.state = int(a.busy ? gnutmap::Answer::Busy : a.firewalled ? gnutmap::Answer::Firewalled : gnutmap::Answer::Direct);
    s.extra.insert(xFirewalled, a.firewalled);
    s.extra.insert(xProgram, mx::mapText(a.program));
    s.extra.insert(xAddress, a.address);
}

void MapSearches::addResults(quint32 id, const QString &user, int files)
{
    One *o = find(id);
    if (!o || files <= 0) return;
    o->run.results += files;
    const int at = o->at.value(user, -1);
    if (at >= 0) o->run.steps[at].results += files;
}

QList<mx::MapRun> MapSearches::runs() const
{
    QList<mx::MapRun> l;
    for (const One &o : m_list) l << o.run;
    return l;
}

// ------------------------------------------------------------------------------------------------- the plugin

QList<mx::MapCounter> GnutellaPlugin::mapCounters() const
{
    QList<mx::MapCounter> l;
    for (int k = 0; k < gnutmap::Messages; ++k) {
        l << mx::MapCounter{QLatin1String("in.") + kMessageNames[k], m_messageCounts->in[k], false};
        l << mx::MapCounter{QLatin1String("out.") + kMessageNames[k], m_messageCounts->out[k], false};
    }
    return l;
}

mx::NetworkMap GnutellaPlugin::networkMap() const
{
    mx::NetworkMap map;
    map.net = mx::Net::Gnutella;
    map.runs = m_mapSearches.runs();
    QHash<QString, int> found;
    if (!map.runs.isEmpty())
        for (const mx::MapStep &s : std::as_const(map.runs.first().steps)) ++found[s.from];

    for (const UltrapeerConnection *c : m_conns) {
        if (c->state() == UltrapeerConnection::Closed) continue;
        const bool linked = c->state() == UltrapeerConnection::Connected;
        mx::MapNode n;
        n.id = c->id();                      // as in servers()
        n.kind = int(Kind::Ultrapeer);
        n.state = int(linked ? Link::Linked : c->state() == UltrapeerConnection::Handshaking ? Link::Greeting : Link::Connecting);
        n.name = mx::mapText(c->vendor());
        n.address = c->id();
        n.transport = c->encrypted() ? QStringLiteral("tls") : QStringLiteral("tcp");
        n.since = c->linkedAt();
        n.answerMs = c->pingMs();
        n.extra.insert(xBytesIn, c->bytesIn());
        n.extra.insert(xBytesOut, c->bytesOut());
        n.extra.insert(xMessagesIn, c->messagesIn());
        n.extra.insert(xMessagesOut, c->messagesOut());
        n.extra.insert(xDeflate, c->compressedIn() || c->compressedOut());
        n.extra.insert(xTable, int(!c->qrpSentAt ? Table::NotSent : c->qrpSentGeneration == m_qrpGeneration ? Table::Current : Table::Old));
        n.extra.insert(xNoQueries, c->hopsFlow() == 0);
        n.extra.insert(xPushProxy, c->pushProxyAddr.isValid());
        n.extra.insert(xFound, found.value(n.id));
        map.nodes << n;
    }

    if (m_mapCells.isEmpty() || m_mapCellsOf != m_qrpGeneration) {
        m_mapCells = QByteArray(kCells, '\0');
        m_mapCellsOf = m_qrpGeneration;
        const uchar *bits = reinterpret_cast<const uchar *>(m_qrp.present().bits());
        const int perCell = m_qrp.nslots() / 8 / kCells;   // bytes
        for (int i = 0; i < kCells * perCell; ++i) m_mapCells[i / perCell] = char(m_mapCells.at(i / perCell) + int(qPopulationCount(bits[i])));
    }
    map.figures.insert(figSlots, m_qrp.nslots());
    map.figures.insert(figSlotsUsed, m_qrp.filled());
    map.figures.insert(figCells, m_mapCells);
    map.figures.insert(figFiles, int(m_shared.size()));
    map.figures.insert(figKnown, m_hosts.size());
    map.figures.insert(figWanted, maxUltrapeers());
    map.figures.insert(figFirewalled, firewalled());
    return map;
}

} // namespace mx::gnut

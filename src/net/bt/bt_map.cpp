// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The DHT for the tab "BitTorrent" of the Networks page. The worker asks libtorrent once a second, only while the
// tab is watched: post_dht_stats() (own ID, buckets, running lookups of each DHT node of the session), then
// dht_live_nodes() for each of them (the ID and address of the nodes in its table). Both copy what libtorrent has in
// memory; neither sends anything. The finished map goes to the main thread, and mapReady() tells the core.
#include "bt_map.h"
#include "bt_plugin_impl.h"

#include <QtCore/QDateTime>

#include <libtorrent/alert_types.hpp>
#include <libtorrent/session.hpp>
#include <libtorrent/session_stats.hpp>

#include <algorithm>
#include <cstring>

#include "mx/maps/bittorrent_map.h"

namespace mx {
namespace bt {

namespace {
constexpr int kAskMs = 1000;
constexpr qint64 kLostMs = 5000;   // an answer that did not come by then does not come (the alert queue was full)

QString fromStd(const std::string &s) { return QString::fromStdString(s); }

QByteArray bytesOf(const lt::sha1_hash &h) { return QByteArray(h.data(), 20); }

QString addressOf(const lt::udp::endpoint &ep) { return endpointString(fromStd(ep.address().to_string()), ep.port()); }

QByteArray distance8(const QByteArray &a, const QByteArray &b)
{
    QByteArray d(8, '\0');
    for (int i = 0; i < 8 && i < a.size() && i < b.size(); ++i)
        d[i] = char(a.at(i) ^ b.at(i));
    return d;
}

int kindOf(const QByteArray &type)
{
    // libtorrent's traversal_algorithm::name(); obfuscated_get_peers begins with the same word
    return type.startsWith("get_peers") ? btmap::FindPeers : type == "bootstrap" ? btmap::Refresh : btmap::OtherLookup;
}

QVariantList numbers(const QList<int> &l)
{
    QVariantList out;
    for (int v : l) out << v;
    return out;
}
}

NetworkMap dhtMap(QList<DhtTable> tables, MapMemory &memory, const std::function<QString(const QByteArray &)> &nameOf,
                  qint64 storedTorrents, qint64 now)
{
    NetworkMap m;
    m.net = Net::BitTorrent;
    m.taken = now;
    MapMemory seen;
    // the same order in every reading, so an ID that two tables share goes to the same one
    std::sort(tables.begin(), tables.end(), [](const DhtTable &a, const DhtTable &b) {
        return a.ipv6 != b.ipv6 ? b.ipv6 : a.local < b.local;
    });
    QVariantList figures;
    QVariantMap lookups;
    QSet<QString> ids;
    for (const DhtTable &t : std::as_const(tables)) {
        figures << QVariantMap{{btmap::kKey, t.local}, {btmap::kIpv6, t.ipv6}, {btmap::kOwnId, t.ownId},
                               {btmap::kInUse, numbers(t.inUse)}, {btmap::kSpare, numbers(t.spare)},
                               {btmap::kRunning, int(t.lookups.size())}};
        for (const DhtTable::Live &l : t.live) {
            MapNode n;
            n.id = l.address;
            if (ids.contains(n.id))            // two connections of this computer know the same node
                n.id += QLatin1Char(' ') + t.local;
            if (ids.contains(n.id)) continue;
            ids.insert(n.id);
            n.kind = btmap::DhtNode;
            n.address = l.address;
            n.transport = QStringLiteral("udp");
            n.place = distance8(l.id, t.ownId);
            const QByteArray key = l.id + n.id.toUtf8();
            n.since = memory.nodes.value(key, now);
            seen.nodes.insert(key, n.since);
            n.extra = {{btmap::kTable, t.local}, {btmap::kNodeId, l.id}};
            m.nodes << n;
        }
        for (const DhtTable::Lookup &l : t.lookups) {
            MapRun r;
            r.kind = kindOf(l.type);
            r.target = l.target;
            // libtorrent gives a lookup no number: two of one kind for one target are told apart by their order
            const QString base = t.local + QLatin1Char(' ') + QString::fromLatin1(l.type) + QLatin1Char(' ') + QString::fromLatin1(l.target.toHex());
            r.id = base;
            for (int i = 2; lookups.contains(r.id); ++i) r.id = base + QLatin1Char(' ') + QString::number(i);
            r.started = memory.lookups.value(r.id, now);
            seen.lookups.insert(r.id, r.started);
            if (r.kind == btmap::FindPeers) r.subject = mapText(nameOf(l.target));
            r.asked = l.waiting + l.answers + l.timeouts;
            r.answered = l.answers;
            lookups.insert(r.id, QVariantMap{{btmap::kTable, t.local}, {btmap::kWaiting, l.waiting},
                                             {btmap::kTimeouts, l.timeouts}, {btmap::kLeft, l.left}});
            m.runs << r;
        }
    }
    std::stable_sort(m.nodes.begin(), m.nodes.end(), [](const MapNode &a, const MapNode &b) { return a.place < b.place; });
    if (m.nodes.size() > kMapMaxNodes) {       // the closest ones stay
        m.nodesLeftOut = int(m.nodes.size()) - kMapMaxNodes;
        m.nodes.resize(kMapMaxNodes);
    }
    std::sort(m.runs.begin(), m.runs.end(), [](const MapRun &a, const MapRun &b) {
        return a.started != b.started ? a.started > b.started : a.id < b.id;
    });
    while (m.runs.size() > kMapOwnRuns) lookups.remove(m.runs.takeLast().id);
    if (!figures.isEmpty())
        m.figures = {{btmap::kTables, figures}, {btmap::kLookups, lookups}, {btmap::kStored, int(storedTorrents)}};
    memory = seen;
    return m;
}

// ------------------------------------------------------------------------------------- the worker's thread

void Worker::setMapWatched(bool on)
{
    if (m_mapWatched == on) return;
    m_mapWatched = on;
    if (!m_mapTimer) {
        m_mapTimer = new QTimer(this);
        m_mapTimer->setInterval(kAskMs);
        connect(m_mapTimer, &QTimer::timeout, this, &Worker::askMap);
    }
    m_mapTables.clear();
    m_mapAskedMs = -1;
    if (!on) {
        m_mapTimer->stop();
        return;
    }
    m_mapTimer->start();
    askMap();
}

void Worker::askMap()
{
    if (!m_mapWatched || !m_ses) return;
    if (!m_online || !m_cfg.dht) {   // no table to ask for
        m_mapTables.clear();
        m_mapAskedMs = -1;
        tellMap();
        return;
    }
    const qint64 now = m_clock.elapsed();
    if (m_mapAskedMs >= 0 && now - m_mapAskedMs < kLostMs) return;   // the last answer is still on its way
    m_mapTables.clear();
    m_mapAskedMs = now;
    m_ses->post_dht_stats();
}

// dht_stats_alert, one per DHT node, all in one go: libtorrent posts them before it sees the first question for the nodes,
// so the tables are complete when the first list of nodes comes
void Worker::mapAlert(lt::alert *a)
{
    if (!m_mapWatched || !m_ses || m_mapAskedMs < 0) return;
    if (auto *s = lt::alert_cast<lt::dht_stats_alert>(a)) {
        const lt::udp::endpoint local = s->local_endpoint;
        if (s->nid.is_all_zeros() && local.port() == 0) {   // the session runs no DHT (off for a proxy, still starting)
            m_mapAskedMs = -1;
            tellMap();
            return;
        }
        DhtTable t;
        t.ownId = bytesOf(s->nid);
        t.local = addressOf(local);
        t.ipv6 = local.address().is_v6();
        for (const lt::dht_routing_bucket &b : s->routing_table) {
            t.inUse << b.num_nodes;
            t.spare << b.num_replacements;
        }
        for (const lt::dht_lookup &l : s->active_requests)
            t.lookups << DhtTable::Lookup{bytesOf(l.target), QByteArray(l.type), l.outstanding_requests, l.responses, l.timeouts, l.nodes_left};
        for (const DhtTable &have : std::as_const(m_mapTables))
            if (have.ownId == t.ownId && have.local == t.local) return;   // of a question asked before the last switch
        m_mapTables << t;
        m_ses->dht_live_nodes(s->nid);
        return;
    }
    if (auto *l = lt::alert_cast<lt::dht_live_nodes_alert>(a)) {
        const QByteArray id = bytesOf(l->node_id);
        bool all = true;
        for (DhtTable &t : m_mapTables) {
            if (t.ownId == id && !t.answered) {
                t.answered = true;
                for (const auto &n : l->nodes()) t.live << DhtTable::Live{bytesOf(n.first), addressOf(n.second)};
            }
            all = all && t.answered;
        }
        if (!all || m_mapTables.isEmpty()) return;
        m_mapAskedMs = -1;
        tellMap();
    }
}

void Worker::tellMap()
{
    auto nameOf = [this](const QByteArray &hash) {
        const Torrent *t = find(QString::fromLatin1(hash.toHex()));
        if (!t) {   // a hybrid torrent is also looked for by its v2 hash; its id is the v1 one
            const lt::sha1_hash h(hash.constData());
            for (const auto &kv : m_t)
                if (kv.second.ti && kv.second.ti->info_hashes().has_v2() && lt::sha1_hash(kv.second.ti->info_hashes().v2.data()) == h) {
                    t = &kv.second;
                    break;
                }
        }
        return !t || t->removing ? QString() : t->ti ? fromStd(t->ti->name()) : t->rec.name;
    };
    const NetworkMap m = dhtMap(m_mapTables, m_mapMemory, nameOf, m_dhtStored, QDateTime::currentMSecsSinceEpoch());
    m_mapTables.clear();
    post([sink = m_sink, m] { sink->wMap(m); });
}

// from every statistics alert that also makes the status: once a second
void Worker::tellMapCounters(lt::span<std::int64_t const> c)
{
    struct Metric { const QString &name; const char *lt; bool level; };
    static const Metric metrics[] = {
        {btmap::kNodes, "dht.dht_nodes", true},
        {btmap::kStoredLevel, "dht.dht_torrents", true},
        {btmap::kFindNodeIn, "dht.dht_find_node_in", false},
        {btmap::kFindPeersIn, "dht.dht_get_peers_in", false},
        {btmap::kAnnounceIn, "dht.dht_announce_peer_in", false},
        {btmap::kPingIn, "dht.dht_ping_in", false},
        {btmap::kFindPeersOut, "dht.dht_get_peers_out", false},
        {btmap::kAnnounceOut, "dht.dht_announce_peer_out", false},
        {btmap::kPingOut, "dht.dht_ping_out", false},
    };
    if (m_mapMetrics.isEmpty())
        for (const Metric &m : metrics) m_mapMetrics << lt::find_metric_idx(m.lt);
    QList<MapCounter> out;
    for (int i = 0; i < m_mapMetrics.size(); ++i) {
        const int at = m_mapMetrics.at(i);
        if (at < 0 || at >= int(c.size())) continue;
        out << MapCounter{metrics[i].name, qint64(c[at]), metrics[i].level};
        if (metrics[i].name == btmap::kStoredLevel) m_dhtStored = qint64(c[at]);
    }
    post([sink = m_sink, out] { sink->wMapCounters(out); });
}

// ----------------------------------------------------------------------------------------- the main thread

void BtPlugin::setMapWatched(bool on)
{
    Worker *w = m_worker;
    toWorker([w, on] { w->setMapWatched(on); });
}

void BtPlugin::askMapForTests()
{
    Worker *w = m_worker;
    toWorker([w] { w->askMap(); });
}

void BtPlugin::wMap(const NetworkMap &m)
{
    if (!m_started) return;   // on its way when the network was stopped
    m_map = m;
    emit mapReady();
}

} // namespace bt
} // namespace mx

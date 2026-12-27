// SPDX-License-Identifier: GPL-3.0-or-later
// Net::Overlay: [maps-1] the network's map (mx/maps/octomx_map.h, docs/designs/network-maps/octomx.md).
// Everything comes from what the running node holds in memory. While it runs hidden over I2P that is the hidden
// identity's: its links, users and rooms; an open address somebody announced is left out.
#include "overlay_plugin_impl.h"

#include "i2p_node.h"
#include "mx/maps/octomx_map.h"

#include <algorithm>

namespace mx::ovl {

namespace om = mx::octomxmap;   // (OverlayPlugin has a Room of its own)

namespace {
constexpr int kMapRooms = 40;                      // the largest ones and those joined
constexpr qint64 kClockSlackMs = 10 * 60 * 1000;   // a user's clock may be ahead by this much
constexpr int kKeepCarrier = 5;                    // presences in a row that others brought, before one of them takes over
constexpr qint64 kKeepCarrierMaxMs = 10 * 60 * 1000;

int messagesOf(const QString &topic)
{
    if (topic == QLatin1String(kTopicPresence)) return om::Presence;
    if (topic == QLatin1String(kTopicRooms)) return om::RoomList;
    if (topic == QLatin1String(kTopicSearch)) return om::Searches;
    if (topic == QLatin1String(kTopicRelay)) return om::Relayed;
    if (topic == QLatin1String(kTopicHashLinks)) return om::HashLinks;
    return topic.startsWith(QLatin1String("mx/room/")) ? om::Rooms : -1;
}
QByteArray placeOf(const QString &hexId) { return QByteArray::fromHex(hexId.left(16).toLatin1()); }
} // namespace

void OverlayPlugin::countMessage(const QString &topic, bool sent)
{
    if (sent && m_peers.isEmpty()) return;   // nobody to send it to
    if (const int k = messagesOf(topic); k >= 0) ++m_mapMessages[hiddenMode() ? 1 : 0][k][sent ? 1 : 0];
}

// Which link a user known through others was last heard through. Several links bring the same presence and the fastest is
// taken, so it would change nearly every minute: the one there is stays until it is gone or was not the first for some time
void OverlayPlugin::noteCarrier(const QString &userId, const QString &nodeId, qint64 heardMs)
{
    const auto u = m_users.find(userId);
    if (u == m_users.end() || !m_peers.contains(nodeId) || m_nodeUser.value(nodeId) == userId) return;   // (their own link)
    if (u->via != nodeId && m_peers.contains(u->via)) {
        const qint64 every = u->presenceIntervalSec > 0 ? u->presenceIntervalSec * qint64(1000) : 120000;   // PROTOCOL.md 4
        if (heardMs - u->viaMs < qMin(kKeepCarrier * every, kKeepCarrierMaxMs)) return;
    }
    u->viaMs = u->via == nodeId ? qMax(u->viaMs, heardMs) : heardMs;
    u->via = nodeId;
}

QList<MapCounter> OverlayPlugin::mapCounters() const
{
    const bool hidden = hiddenMode();
    QList<MapCounter> out;
    for (int k = 0; k < om::MessageKinds; ++k)
        for (int sent = 0; om::speaksOf(k, hidden) && sent < 2; ++sent)
            out << MapCounter{om::counterName(k, sent == 1, hidden), m_mapMessages[hidden ? 1 : 0][k][sent], false};
    return out;
}

NetworkMap OverlayPlugin::networkMap() const
{
    NetworkMap map;
    map.net = Net::Overlay;
    if (!m_running || !m_node) return map;
    const bool hidden = hiddenMode();
    const qint64 now = nowMs();
    map.figures.insert(QLatin1String(om::kYou), mapText(m_displayName));
    map.figures.insert(QLatin1String(om::kFiles), int(m_shared.size()));
    map.figures.insert(QLatin1String(om::kHidden), hidden);

    auto shown = [hidden](const QString &address) {   // hidden: I2P addresses only
        return hidden && !I2pNode::isI2pAddress(address) ? QString() : mapText(address);
    };
    auto fillUser = [&](MapNode &n, const QString &uid, const UserInfo &u) {
        n.kind = om::User;
        n.name = mapText(u.name.isEmpty() ? userRefFor(uid).name : u.name);
        n.size = u.files;
        n.extra.insert(QLatin1String(om::kUser), uid);
        if (const QString s = mapText(u.client).trimmed(); !s.isEmpty()) n.extra.insert(QLatin1String(om::kProgram), s);
        if (!u.conn.isEmpty()) n.extra.insert(QLatin1String(om::kLine), mapText(u.conn));
        if (u.sinceMs > 0 && u.sinceMs < now + kClockSlackMs) n.extra.insert(QLatin1String(om::kOnline), u.sinceMs);
        if (onHotlist(uid)) n.extra.insert(QLatin1String(om::kHotlist), true);
        if (isIgnoredUser(uid)) n.extra.insert(QLatin1String(om::kIgnored), true);
    };
    auto byId = [](const MapNode &a, const MapNode &b) { return a.id < b.id; };

    // the links, as servers() has them
    QSet<QString> linked, links;
    const QList<RatsPeer> peers = m_node->peers();
    for (const RatsPeer &p : peers) links.insert(p.id);
    for (const RatsPeer &p : peers) {
        MapNode n;
        n.id = p.id;
        n.address = shown(p.address);
        n.transport = p.transport;
        n.inbound = p.inbound;
        if (links.contains(p.via)) n.via = p.via;   // relayed: who carries it
        const auto st = m_peers.constFind(p.id);
        if (st != m_peers.constEnd()) {
            n.since = st->connectedMs;
            n.heard = st->lastRxMs;
        }
        const QString uid = m_nodeUser.value(p.id);
        const UserInfo *u = uid.isEmpty() ? nullptr : user(uid);
        if (u) {
            fillUser(n, uid, *u);
            n.state = om::Linked;
            // a second link to the same user (one open, one over I2P) gets a place of its own
            n.place = placeOf(u->nodeId == p.id ? uid : p.id);
            linked.insert(uid);
        } else {
            n.kind = om::Connecting;
            n.state = om::Waiting;
            n.place = placeOf(p.id);
        }
        map.nodes << n;
    }
    std::sort(map.nodes.begin(), map.nodes.end(), byId);

    // rooms: roomList() has the largest first
    QList<MapNode> rooms;
    for (const ChatRoomInfo &r : roomList()) {
        const auto own = m_rooms.constFind(r.id);
        const bool joined = own != m_rooms.constEnd() && own->joined;
        if (!joined && rooms.size() >= kMapRooms) continue;
        MapNode n;
        n.id = QStringLiteral("room:") + r.id;
        n.kind = om::Room;
        n.state = joined ? om::Joined : om::NotJoined;
        n.name = mapText(r.name);
        n.size = r.users;
        if (!r.topic.isEmpty()) n.extra.insert(QLatin1String(om::kTopic), mapText(r.topic));
        rooms << n;
    }
    map.nodes << rooms;

    // everybody else who is online. Too many: those of the Hotlist stay, then those with the most files
    QList<MapNode> known;
    for (auto it = m_users.cbegin(); it != m_users.cend(); ++it) {
        if (!it->online || linked.contains(it.key())) continue;
        MapNode n;
        n.id = QStringLiteral("user:") + it.key();
        fillUser(n, it.key(), *it);
        n.state = om::Known;
        n.heard = it->lastSeenMs;
        n.place = placeOf(it.key());
        if (links.contains(it->via)) {
            n.via = it->via;
            n.extra.insert(QLatin1String(om::kViaHeard), it->viaMs);
        }
        for (const QString &a : it->addrs)   // the first one others can dial; an I2P one only when there is no other
            if (const QString s = shown(a); !s.isEmpty() && (n.address.isEmpty() || (I2pNode::isI2pAddress(n.address) && !I2pNode::isI2pAddress(a))))
                n.address = s;
        known << n;
    }
    const int left = qMax(0, kMapMaxNodes - int(map.nodes.size()));
    if (known.size() > left) {
        std::sort(known.begin(), known.end(), [](const MapNode &a, const MapNode &b) {
            const bool ha = a.extra.contains(QLatin1String(om::kHotlist)), hb = b.extra.contains(QLatin1String(om::kHotlist));
            if (ha != hb) return ha;
            return a.size != b.size ? a.size > b.size : a.id < b.id;
        });
        map.nodesLeftOut = int(known.size()) - left;
        known.resize(left);
    }
    std::sort(known.begin(), known.end(), byId);
    map.nodes << known;
    return map;
}

} // namespace mx::ovl

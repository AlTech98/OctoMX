// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of ed3k (mx/maps/ed3k_map.h). Everything here reads what the node, its table, the publisher and the
// transfers hold in memory: no packet, no lookup, no file.
#include <QtCore/QDateTime>

#include <algorithm>

#include "ed3k_plugin_impl.h"
#include "mx/maps/ed3k_map.h"

namespace mx::ed3k {

QList<Kad::TableRow> Kad::tableRows() const
{
    const QByteArray own = m_routing.isEmpty() ? ownRouting() : m_routing;
    const qint64 t = Node::now(), hour = 3600 * Node::second();
    QList<TableRow> l;
    l.reserve(m_table.size());
    for (const Entry &e : m_table)
        l << TableRow{e.c, distance(own, routing(e.c)).left(8), e.fails, e.checked, t - e.checked >= hour};
    return l;
}

int Kad::answersLastMinute() const
{
    const qint64 from = Node::now() - 60 * 1000;
    int n = 0;
    for (auto it = m_load.crbegin(); it != m_load.crend() && it->first > from; ++it) ++n;
    return n;
}

Publisher::Counts Publisher::sourceCounts() const
{
    Counts c;
    const qint64 wall = unixNow(), awake = Kad::awakeNow();
    for (const Item &i : m_sources) {
        // as sourceRecord(): a store of this run on the clock that counts sleep, one of the last run by the wall clock
        const bool alive = i.storedAwake ? awake - i.storedAwake < kSourceLifeSec * 1000 : wall < i.storedAt + kSourceLifeSec;
        if (i.storedAt > 0 && i.addr == m_addr && alive) ++c.done;
        else ++(i.failed ? c.failed : c.waiting);
    }
    return c;
}

Publisher::Counts Publisher::wordCounts() const
{
    Counts c;
    const qint64 wall = unixNow();
    for (const Item &i : m_words) {
        if (i.storedAt > 0 && wall < i.expires) ++(i.full ? c.full : c.done);   // also while storing it again fails
        else ++(i.failed ? c.failed : c.waiting);
    }
    return c;
}

QHash<QByteArray, Uploads::Peer> Uploads::peers() const
{
    QHash<QByteArray, Peer> h;
    for (auto it = m_ups.cbegin(); it != m_ups.cend(); ++it) h.insert(it.key(), Peer{it->root, it->slot});
    return h;
}

NetworkMap Ed3kPlugin::networkMap() const
{
    using namespace ed3kmap;
    NetworkMap map;
    map.net = Net::Ed3k;
    map.taken = QDateTime::currentMSecsSinceEpoch();
    if (!m_started) return map;
    Kad *kad = m_node->kad();
    // the node counts on a clock of its own. The difference is kept while it holds, or every time would move by a
    // millisecond now and then and the map would never be the same twice; it jumps after a sleep or when the clock is set
    if (const qint64 offset = map.taken - Node::now(); qAbs(offset - m_wallOffset) > 2000) m_wallOffset = offset;
    const auto wall = [this](qint64 t) { return t > 0 ? t + m_wallOffset : 0; };

    // the files, by node
    const auto nameOf = [this](const QByteArray &root) {
        for (const Wanted &w : m_wanted)
            if (w.root == root && !w.name.isEmpty()) return mapText(w.name);
        const SharedRoot *f = m_share->find(root);
        return f ? mapText(f->file.name) : QString();
    };
    struct Files { QStringList takes, waits; };
    QHash<QByteArray, Files> down;
    for (const std::weak_ptr<FileValues> &w : m_values) {
        const std::shared_ptr<FileValues> f = w.lock();
        if (!f || f->sources.isEmpty()) continue;
        const QString name = nameOf(f->root);
        for (const Ed3kSource *s : std::as_const(f->sources)) {
            if (s->state() == RangeSource::Idle || s->state() == RangeSource::Failed || s->state() == RangeSource::Closed) continue;
            Files &of = down[s->peerId()];
            QStringList &l = s->hasSlot() ? of.takes : of.waits;
            if (l.size() < kMaxFiles) l << name;
        }
    }
    const QHash<QByteArray, Uploads::Peer> up = m_uploads->peers();

    // the open connections, one node for each peer
    QHash<QByteArray, const Node::Session *> open;
    QHash<QByteArray, int> roles;
    const QHash<QuicConn *, Node::Session> &sessions = m_node->sessionMap();
    for (const Node::Session &s : sessions) {
        if (!s.conn || !s.conn->isReady() || !s.helloDone) continue;
        const QByteArray id = s.conn->peerId();
        roles[id] |= (s.relayForUs ? RoleRelay : 0) | (s.leafOfOurs ? RoleLeaf : 0) | (s.hello.caps & CapIndex ? RoleIndex : 0)
                   | ((s.hello.caps & CapRouter) && s.hello.nat == 1 ? RoleRouter : 0);
        const Node::Session *&used = open[id];
        used = used ? m_node->session(m_node->connectionTo(id)) : &s;   // two to one peer: the one that is used
        if (!used) used = &s;
    }
    QHash<QByteArray, Kad::TableRow> table;
    const QList<Kad::TableRow> rows = kad->tableRows();
    for (const Kad::TableRow &r : rows) table.insert(r.c.id, r);

    const auto addTable = [&](MapNode *n, const Kad::TableRow &r) {
        n->state = r.fails ? CheckFailed : r.due ? CheckDue : Checked;
        n->place = r.place;
        n->heard = wall(r.checked);
    };
    for (auto it = open.cbegin(); it != open.cend(); ++it) {
        const Node::Session &s = **it;
        MapNode n;
        n.id = QString::fromLatin1(it.key().toHex());
        n.name = mapText(s.hello.agent);
        n.address = s.conn->remote().toString();
        if (!s.helper.isEmpty()) n.via = QString::fromLatin1(s.helper.toHex());
        n.transport = QStringLiteral("udp");
        n.inbound = !s.conn->weDialled();
        n.since = wall(s.since);
        n.answerMs = s.answerMs;
        int r = roles.value(it.key());
        if (const auto d = down.constFind(it.key()); d != down.cend()) {
            r |= RoleUser;
            if (!d->takes.isEmpty()) n.extra.insert(Downloads, d->takes);
            if (!d->waits.isEmpty()) n.extra.insert(WaitsFor, d->waits);
        }
        if (const auto u = up.constFind(it.key()); u != up.cend()) {
            r |= RoleUser;
            n.extra.insert(u->slot ? Upload : UploadWaits, nameOf(u->root));
        }
        n.kind = r & RoleRelay ? Relay : r & RoleIndex ? IndexNode : r & RoleUser ? User : r & RoleLeaf ? Leaf : r & RoleRouter ? Router : Other;
        n.extra.insert(Open, true);
        n.extra.insert(Roles, r);
        if (const auto t = table.constFind(it.key()); t != table.cend()) addTable(&n, *t);
        map.nodes << n;
    }
    for (const Kad::TableRow &r : rows) {
        if (open.contains(r.c.id)) continue;
        MapNode n;
        n.id = QString::fromLatin1(r.c.id.toHex());
        n.kind = Router;
        n.address = r.c.ep.toString();
        n.transport = QStringLiteral("udp");
        n.extra.insert(Roles, int(RoleRouter));
        addTable(&n, r);
        map.nodes << n;
    }
    // by kind, the oldest first. Of a very long list the end is left out: connections without a role, before them the
    // contacts that are not connected
    const auto rank = [](const MapNode &n) { return n.extra.value(Open).toBool() ? n.kind == Other ? Other + 1 : n.kind : int(Other); };
    std::sort(map.nodes.begin(), map.nodes.end(), [&rank](const MapNode &a, const MapNode &b) {
        const int x = rank(a), y = rank(b);
        return x != y ? x < y : a.since != b.since ? a.since < b.since : a.id < b.id;
    });
    if (map.nodes.size() > kMapMaxNodes) {
        map.nodesLeftOut = int(map.nodes.size()) - kMapMaxNodes;
        map.nodes.resize(kMapMaxNodes);
    }

    QVariantMap &f = map.figures;
    const Node::Nat nat = m_node->nat();
    f.insert(ReachNow, nat == Node::NatOpen ? ReachOpen : nat == Node::NatUnknown ? ReachUnknown
                       : nat == Node::NatSymmetric || m_node->testsWithoutProbe() > 0 ? ReachClosed : ReachNotConfirmed);
    f.insert(Reachable, m_node->sourceReachable());
    f.insert(OwnId, QString::fromLatin1(m_node->id().toHex()));
    const Endpoint own = m_node->ownEndpoint();
    f.insert(OwnAddress, own.isValid() ? own.toString() : QString());
    f.insert(CanStore, kad->canStore());
    f.insert(FilesRead, int(m_share->files().size()));
    f.insert(FilesWaiting, m_share->waiting());
    const Publisher::Counts places = m_publish->sourceCounts(), words = m_publish->wordCounts();
    f.insert(PlacesDone, places.done);
    f.insert(PlacesWaiting, places.waiting);
    f.insert(PlacesFailed, places.failed);
    f.insert(WordsDone, words.done);
    f.insert(WordsWaiting, words.waiting);
    f.insert(WordsFailed, words.failed);
    f.insert(WordsFull, words.full);
    const bool serves = m_node->options().indexNode || m_node->actsAsRouter();
    f.insert(Serves, serves);
    if (serves) {
        f.insert(Records, kad->records() ? kad->records()->records() : 0);
        f.insert(Relayed, m_node->relayedLeaves());
        f.insert(RelaySlots, m_node->options().indexNode ? 200 : m_node->options().relaySlots);
        f.insert(Answers, kad->answersLastMinute());
    }
    return map;
}

} // namespace mx::ed3k

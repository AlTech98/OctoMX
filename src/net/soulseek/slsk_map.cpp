// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek: [maps-1] the map of the network (mx/maps/soulseek_map.h, docs/designs/network-maps/soulseek.md): the server,
// our place in the search tree, the connections to users, who answered the user's last searches. Everything is read from
// memory: nothing is sent, nobody is asked. The searches of others are counted, their words are not looked at here.
#include "slsk_plugin_impl.h"
#include "slsk_source.h"
#include "slsk_upload.h"

#include "mx/maps/soulseek_map.h"

#include <QtCore/QDateTime>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpSocket>

namespace mx::slsk {

using namespace mx::slskmap;   // (in the plugin's own functions some of its names hide those: map:: there)
namespace map = mx::slskmap;

namespace {
constexpr qint64 kFromServerMs = 60000;      // the server counts as the source of the searches this long after one
const char kLinkProperty[] = "mxMapLink";    // on the socket of a file connection, whose link is gone

QString addressText(const QHostAddress &ip, quint16 port)
{
    bool v4 = false;
    const quint32 a = ip.toIPv4Address(&v4);
    if (ip.isNull() || (v4 && a == 0)) return QString();
    return QStringLiteral("%1:%2").arg(v4 ? QHostAddress(a).toString() : ip.toString()).arg(port);
}

void put(QVariantMap *m, QLatin1StringView key, bool on) { if (on) m->insert(key, true); }

mx::MapNode fileNode(const QTcpSocket *s, const QString &user, Purpose purpose, const QString &file)
{
    const QVariantMap link = s->property(kLinkProperty).toMap();
    mx::MapNode n;
    n.id = link.value(QStringLiteral("id")).toString();
    n.kind = Connection;
    n.state = purpose;
    n.name = mapText(user);
    n.address = addressText(s->peerAddress(), s->peerPort());
    n.transport = QStringLiteral("tcp");
    n.inbound = link.value(QStringLiteral("in")).toBool();
    n.since = link.value(QStringLiteral("since")).toLongLong();
    put(&n.extra, extra::ThroughServer, link.value(QStringLiteral("server")).toBool());
    n.extra.insert(extra::File, mapText(file));
    return n;
}

QString linkId(quint64 number) { return QStringLiteral("link-%1").arg(number); }
}

// ---------------------------------------------------------------- connections
quint64 PeerLink::s_number = 0;

void PeerLink::nowReady()
{
    m_ready = true;
    m_openedAt = QDateTime::currentMSecsSinceEpoch();
}

void PeerLink::noteForMap(QTcpSocket *s) const
{
    s->setProperty(kLinkProperty, QVariantMap{{QStringLiteral("id"), linkId(m_number)}, {QStringLiteral("in"), !m_out},
                                              {QStringLiteral("since"), m_openedAt}, {QStringLiteral("server"), throughServer()}});
}

bool SlskSource::mapNode(mx::MapNode *n) const
{
    if (!m_file) return false;
    *n = fileNode(m_file, m_user, FileIn, baseName(m_path));
    return true;
}

QList<mx::MapNode> UploadQueue::mapNodes(QSet<QString> *users) const
{
    QList<mx::MapNode> l;
    for (const UpPtr &u : m_ups) {
        users->insert(u->user);
        if (u->sock) l << fileNode(u->sock, u->user, FileOut, baseName(u->path));
    }
    return l;
}

mx::MapNode SoulseekPlugin::mapNode(const PeerLink *l, const QSet<QString> &partners) const
{
    mx::MapNode n;
    n.id = linkId(l->number());
    n.kind = l == m_parent.data() ? map::Parent : map::Connection;
    n.name = mapText(l->user());
    if (l->isReady() || !l->isOut())
        n.address = addressText(QHostAddress(l->peerIp()), l->socket() ? l->socket()->peerPort() : quint16(0));
    n.transport = QStringLiteral("tcp");
    n.inbound = !l->isOut();
    n.since = l->openedAt();
    put(&n.extra, extra::ThroughServer, l->throughServer());
    put(&n.extra, extra::Obfuscated, l->isObfuscated());
    // (whom we called for the search tree, the server named with the address)
    put(&n.extra, extra::Claimed, !l->trusted && !l->isOut() && !l->user().isEmpty());
    if (l == m_parent.data()) {
        n.state = Searches;
        n.extra.insert(extra::Level, qMax(0, m_level - 1));
        return n;
    }
    const auto cand = m_candidates.constFind(const_cast<PeerLink *>(l));
    if (cand != m_candidates.constEnd() && cand->level >= 0) n.extra.insert(extra::Level, cand->level);
    n.state = !l->isReady() ? map::Opening
            : l->type() == 'D' ? map::Candidate
            : l->type() == 'F' ? FileStarting
            : l->answered ? AnsweredYou
            : l->brief ? YourAnswer
            : partners.contains(l->user()) ? AboutFiles : Messages;
    return n;
}

// ---------------------------------------------------------------- the map
mx::NetworkMap SoulseekPlugin::networkMap() const
{
    mx::NetworkMap m;
    m.net = net();
    m.taken = QDateTime::currentMSecsSinceEpoch();
    const bool in = m_login == LoggedIn;
    const auto entries = servers();
    for (const mx::ServerEntry &e : entries) {
        mx::MapNode n;
        n.id = e.id;
        n.kind = map::Server;
        n.state = in ? map::LoggedIn : map::NotLoggedIn;
        n.address = e.address;
        n.transport = QStringLiteral("tcp");
        n.since = in ? m_mapLoginAt : 0;
        m.nodes << n;
    }
    const auto add = [&m](const mx::MapNode &n) {
        if (m.nodes.size() < mx::kMapMaxNodes) m.nodes << n;
        else ++m.nodesLeftOut;
    };
    if (m_parent && !m_parent->isClosed()) {
        add(mapNode(m_parent, {}));
        if (m_level >= 2 && !m_root.isEmpty() && m_root != m_parent->user()) {
            mx::MapNode n;
            n.kind = BranchTop;
            n.id = QStringLiteral("top-of-branch");
            n.name = mapText(m_root);
            add(n);
        }
        m.figures.insert(figure::Level, m_level);
    }
    QSet<QString> partners;
    const QList<mx::MapNode> ups = m_uploads->mapNodes(&partners);
    for (const SlskSource *s : m_sources) {
        partners.insert(s->user());
        mx::MapNode n;
        if (s->mapNode(&n)) add(n);
    }
    for (const mx::MapNode &n : ups) add(n);
    for (const PeerLink *l : m_links)
        if (l != m_parent && !l->isClosed()) add(mapNode(l, partners));

    const qint64 now = m_clock.elapsed();
    m.figures.insert(figure::SearchSource,
                     int(!in || !m_wantSearches ? NotAsked
                         : m_parent             ? FromParent
                         : m_mapFromServerAt >= 0 && now - m_mapFromServerAt < kFromServerMs ? FromServer : Nobody));
    if (in) {
        m.figures.insert(figure::UserName, mapText(m_user));
        if (m_countsTrace.sentAt >= m_mapLoginAt && m_countsTrace.times > 0) {
            m.figures.insert(figure::Folders, int(m_countsTrace.folders));
            m.figures.insert(figure::Files, int(m_countsTrace.files));
        }
        put(&m.figures, figure::Reached, m_lastIncoming >= 0 && !m_hidden && m_port != 0);
    }
    QVariantMap nothing;
    for (const auto &s : m_mapSearches) {
        m.runs << s->run;
        if (s->nothingFits) nothing.insert(s->run.id, s->nothingFits);
    }
    if (!nothing.isEmpty()) m.figures.insert(figure::NothingFits, nothing);
    return m;
}

QList<mx::MapCounter> SoulseekPlugin::mapCounters() const
{
    return {{QString(counter::Passed), m_mapPassed, false}, {QString(counter::Matched), qint64(m_answerStats.matched), false}};
}

// ---------------------------------------------------------------- the user's last searches
void SoulseekPlugin::mapSearchSent(Search *s)
{
    if (s->q.background) return;   // a wish of a running download: the user did not search
    s->map = std::make_shared<MapSearch>();
    mx::MapRun &r = s->map->run;
    r.id = QStringLiteral("search-%1").arg(s->number);
    r.subject = mapText((s->q.text + QLatin1Char(' ') + s->q.text2).simplified());
    r.started = QDateTime::currentMSecsSinceEpoch();
    m_mapSearches.prepend(s->map);
    while (m_mapSearches.size() > mx::kMapUserRuns) m_mapSearches.removeLast();
}

void SoulseekPlugin::mapSearchEnded(Search *s)
{
    if (s->map && s->map->run.ended == 0) s->map->run.ended = s->map->run.started + m_clock.elapsed() - s->sentAt;
}

void SoulseekPlugin::mapAnswer(Search *s, const QString &user, const SearchResponse &a, int fits)
{
    if (!s->map) return;
    mx::MapRun &r = s->map->run;
    const QString name = mapText(user);
    if (fits > 0) {
        r.results += fits;
        for (mx::MapStep &o : r.steps)
            if (o.node == name) { o.results += fits; return; }   // the same name from another address
    }
    ++r.answered;
    if (fits <= 0) { ++s->map->nothingFits; return; }
    if (r.steps.size() >= mx::kMapMaxSteps) { ++r.stepsLeftOut; return; }
    mx::MapStep t;
    t.node = name;
    t.state = a.slotFree ? FreeSlot : a.queue >= quint32(kLongQueue) ? LongQueue : ShortQueue;
    t.asked = r.started;
    t.answered = r.started + m_clock.elapsed() - s->sentAt;
    t.results = fits;
    t.extra.insert(answer::Speed, qint64(a.speed));
    t.extra.insert(answer::Waiting, int(qMin(a.queue, 1000000u)));
    r.steps << t;
}

void SoulseekPlugin::forgetMapRuns() { m_mapSearches.clear(); }

// ---------------------------------------------------------------- the searches of others
void SoulseekPlugin::mapSearchOfOther(const QString &user)
{
    if (user == m_user) return;   // our own one comes back to us, too
    ++m_mapPassed;
    if (!m_parent) m_mapFromServerAt = m_clock.elapsed();
}

} // namespace mx::slsk

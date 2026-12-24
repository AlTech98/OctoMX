// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/core_text.h"
#include "ui/models/server_model.h"

#include <algorithm>

#include "mx/services.h"
#include "ui/kit/colors.h"
#include "ui/kit/format.h"
#include "ui/kit/plain_text.h"
#include "ui/models/roles.h"

namespace mx::ui {

namespace {
bool s_hideAddresses = false;

bool sameServer(const ServerEntry &a, const ServerEntry &b)
{
    return a.id == b.id && a.state == b.state && a.name == b.name && a.address == b.address && a.users == b.users
        && a.files == b.files && a.nodes == b.nodes && a.pingMs == b.pingMs && a.isStatic == b.isStatic
        && QString(a.description) == QString(b.description);
}
}

bool hideAddresses() { return s_hideAddresses; }
void setHideAddresses(bool on) { s_hideAddresses = on; }

QString shownAddress(const QString &address)
{
    //: Networks page: in place of an address or ID while "Hide Addresses" is on
    return s_hideAddresses && !address.isEmpty() ? QObject::tr("hidden") : address;
}

QString withoutAddresses(const QString &text, const QStringList &addresses)
{
    if (!s_hideAddresses || text.isEmpty())
        return text;
    QStringList all;                         // each with its port, then without: a server without a name is called by its host
    for (const QString &a : addresses) {
        if (a.isEmpty()) continue;
        all << a;
        const qsizetype port = a.lastIndexOf(QLatin1Char(':'));
        if (port > 0) all << a.left(port);
    }
    std::sort(all.begin(), all.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
    QString t = text;
    for (const QString &a : std::as_const(all))
        t.replace(a, shownAddress(a), Qt::CaseInsensitive);
    return t;
}

QString networkTextWithoutAddresses(const NetworkService *net, Net n, const QString &text)
{
    if (!s_hideAddresses || n == Net::Unknown)
        return text;
    QStringList l;
    for (const ServerEntry &e : net->servers(n)) l << e.address;
    return withoutAddresses(text, l);
}

ServerModel::ServerModel(mx::NetworkService *net, mx::Net n, QObject *parent) : QAbstractTableModel(parent), m_net(net), m_of(n)
{
    connect(Colors::instance(), &Colors::changed, this, [this] {
        if (!m_rows.isEmpty())
            emit dataChanged(index(0, 0), index(int(m_rows.size()) - 1, columnCount() - 1));
    });
}

void ServerModel::setColumns(const QList<RowColumn> &columns)
{
    beginResetModel();
    m_columns = columns;
    endResetModel();
}

void ServerModel::reload()
{
    m_servers = m_of == Net::Unknown ? QList<ServerEntry>() : m_net->servers(m_of);
    merge();
}

void ServerModel::setNodes(const QList<MapNode> &nodes)
{
    m_nodes = nodes;
    merge();
}

// the servers in their order, then the nodes that are no server. Rows stay where they are while their id is there, so the
// selection and the place of the list are kept; only rows that changed are drawn again
void ServerModel::merge()
{
    QList<NetRow> fresh;
    fresh.reserve(m_servers.size() + m_nodes.size());
    QHash<QString, int> at;
    for (const ServerEntry &e : std::as_const(m_servers)) {
        if (at.contains(e.id))
            continue;
        NetRow r;
        r.id = e.id;
        r.hasServer = true;
        r.server = e;
        at.insert(e.id, int(fresh.size()));
        fresh << r;
    }
    for (const MapNode &n : std::as_const(m_nodes)) {
        const auto it = at.constFind(n.id);
        if (it != at.constEnd()) {
            fresh[it.value()].hasNode = true;
            fresh[it.value()].node = n;
            continue;
        }
        if (m_nodeFilter && !m_nodeFilter(n))
            continue;
        NetRow r;
        r.id = n.id;
        r.hasNode = true;
        r.node = n;
        at.insert(n.id, int(fresh.size()));
        fresh << r;
    }
    // rows that are gone, from the end
    for (int i = int(m_rows.size()) - 1; i >= 0; --i) {
        if (at.contains(m_rows.at(i).id))
            continue;
        int first = i;
        while (first > 0 && !at.contains(m_rows.at(first - 1).id))
            --first;
        beginRemoveRows(QModelIndex(), first, i);
        m_rows.erase(m_rows.begin() + first, m_rows.begin() + i + 1);
        endRemoveRows();
        i = first;
    }
    QSet<QString> kept;
    for (int i = 0; i < m_rows.size(); ++i) {
        const NetRow &n = fresh.at(at.value(m_rows.at(i).id));
        kept.insert(n.id);
        const NetRow &o = m_rows.at(i);
        const bool same = o.hasServer == n.hasServer && o.hasNode == n.hasNode && (!n.hasServer || sameServer(o.server, n.server))
                       && (!n.hasNode || o.node == n.node);
        if (same)
            continue;
        m_rows[i] = n;
        if (columnCount() > 0)
            emit dataChanged(index(i, 0), index(i, columnCount() - 1));
    }
    QList<NetRow> added;
    for (const NetRow &r : std::as_const(fresh))
        if (!kept.contains(r.id))
            added << r;
    if (added.isEmpty())
        return;
    beginInsertRows(QModelIndex(), int(m_rows.size()), int(m_rows.size() + added.size()) - 1);
    m_rows << added;
    endInsertRows();
}

QModelIndex ServerModel::indexOf(const QString &id) const
{
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows.at(i).id == id)
            return index(i, 0);
    return {};
}

QString ServerModel::serverStatusText(const ServerEntry &e)
{
    switch (e.state) {
    case ConnState::Connected: {
        QStringList parts;
        // [ui-e] DHT bootstrap rows (BitTorrent, Kad, rats) count nodes, not users (qa-1 finding)
        const bool dht = e.net == Net::BitTorrent || e.net == Net::Kad || e.net == Net::Rats;
        // The core reports DHT rows in ServerEntry::nodes; an older plugin may still put the count in users.
        const qint64 nodes = e.nodes >= 0 ? e.nodes : (dht ? e.users : -1);
        const qint64 users = dht ? -1 : e.users;
        if (nodes >= 0)
            parts << (QObject::tr("%1 node(s)", nullptr, int(nodes)).arg(fmt::number(nodes)));
        if (users >= 0)
            parts << (QObject::tr("%1 user(s)", nullptr, int(users)).arg(fmt::number(users)));   // [qa-2] not "1 users"
        if (e.files >= 0)
            parts << (QObject::tr("%1 file(s)", nullptr, int(e.files)).arg(fmt::number(e.files)));
        return parts.isEmpty() ? QObject::tr("Ready") : QObject::tr("Ready (%1)").arg(parts.join(QStringLiteral(", ")));
    }
    case ConnState::Connecting:
        return QObject::tr("Connecting...");
    case ConnState::Error:
        return e.description.isEmpty() ? QObject::tr("Connection refused") : e.ownDescription ? coreText(e.description) : QString(e.description);
    case ConnState::Disabled:
        return QObject::tr("Disabled");
    default:
        return e.ownDescription ? coreText(e.description) : QString(e.description);   // [lang-1] typed per row
    }
}

QString ServerModel::networkRowText(const NetworkStatus &s, bool enabled, const ShownText &reachWords)
{
    // [ed3k-12] ed3k is a preview in 6.02: its row says so
    const QString name = s.net == Net::Ed3k ? QObject::tr("ed3k (preview)") : netName(s.net);
    return QStringLiteral("[%1]  %2").arg(name, networkStateText(s, enabled, reachWords));
}

QString ServerModel::networkStateText(const NetworkStatus &s, bool enabled, const ShownText &reachWords)
{
    // [ui-e] the original WinMX wording uses commas; [lang-1] each part in the language shown
    QString status;
    if (!s.statusText.typed().isNull()) {   // [lang-1] review 3: typed from the plugin
        status = coreText(s.statusText).replace(QStringLiteral(" \u00B7 "), QStringLiteral(", "));
    } else {
        QStringList parts = s.statusText.split(QStringLiteral(" \u00B7 "));
        for (QString &p : parts)
            p = coreText(p);
        status = parts.join(QStringLiteral(", "));
    }
    if (!enabled && (s.net != Net::Soulseek || status.isEmpty()))   // [slsk-1] it says what it needs (an account)
        status = QObject::tr("Disabled");
    else if (status.isEmpty())
        status = s.state == ConnState::Connected ? QObject::tr("Ready")
               : s.state == ConnState::Connecting ? QObject::tr("Connecting...")
                                                  : QObject::tr("Not connected");
    // [fw-ui] connected, but others cannot reach it: said in the row's own terse words, after its state
    if (enabled && s.state == ConnState::Connected && !reachWords.isEmpty())
        status += QStringLiteral(", ") + coreText(reachWords);
    return status;
}

QString ServerModel::networkRowText(const NetworkStatus &s, bool enabled)
{
    return networkRowText(s, enabled, ShownText());
}

QColor ServerModel::stateColor(ConnState s)
{
    switch (s) {
    case ConnState::Connected: return color(keys::colors::ServerConnected);
    case ConnState::Connecting: return color(keys::colors::ServerConnecting);
    case ConnState::Disabled: return color(ckeys::ListInactive);
    default: return color(keys::colors::ServerDisconnected);
    }
}

QString ServerModel::rowName(const NetRow &r)
{
    if (r.hasServer) {
        const ServerEntry &e = r.server;
        // [iss-13] one line
        return oneLine(e.name.isEmpty() ? netName(e.net) : e.ownName ? coreText(e.name) : withoutAddresses(e.name, {e.address}));
    }
    return oneLine(r.node.name);
}

QString ServerModel::rowAddress(const NetRow &r)
{
    return oneLine(shownAddress(r.hasServer ? r.server.address : r.node.address));
}

QVariant ServerModel::headerData(int section, Qt::Orientation o, int role) const
{
    if (o != Qt::Horizontal || section < 0 || section >= m_columns.size())
        return {};
    if (role == Qt::DisplayRole)
        return m_columns.at(section).title;
    if (role == Qt::TextAlignmentRole)
        return int((m_columns.at(section).right ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    return {};
}

QVariant ServerModel::data(const QModelIndex &i, int role) const
{
    if (!i.isValid() || i.row() >= m_rows.size() || i.column() >= m_columns.size())
        return {};
    const NetRow &r = m_rows.at(i.row());
    const RowColumn &c = m_columns.at(i.column());
    switch (role) {
    case Qt::DisplayRole: return c.text ? oneLine(c.text(r)) : QString();
    case SortRole: return c.sort ? c.sort(r) : c.text ? QVariant(c.text(r).toCaseFolded()) : QVariant();
    case Qt::TextAlignmentRole: return int((c.right ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    case Qt::ForegroundRole:
        if (c.color) {
            const QColor own = c.color(r);
            if (own.isValid())
                return own;
        }
        return r.hasServer ? QVariant(stateColor(r.server.state)) : QVariant();
    case IdRole: return r.id;
    case KindRole: return r.hasServer ? 1 : 2;
    default: return {};
    }
}

} // namespace mx::ui

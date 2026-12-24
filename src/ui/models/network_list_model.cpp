// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/models/network_list_model.h"

#include <QtGui/QPainter>
#include <QtGui/QPixmap>

#include "mx/services.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/models/roles.h"
#include "ui/models/server_model.h"
#include "ui/pages/networks/network_actions.h"

namespace mx::ui {

namespace {
// a check box in the list's own colours: a list has no place for a real one
QPixmap box(bool on, const QColor &c)
{
    QPixmap pm(SS(13, 13));
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    const int w = uiLine();
    p.fillRect(pm.rect(), c);
    p.fillRect(pm.rect().adjusted(w, w, -w, -w), color(keys::colors::ListBackground));
    if (on) {
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(c, S(2)));
        p.drawPolyline(QPolygonF({QPointF(S(3), S(6)), QPointF(S(5.5), S(9)), QPointF(S(10), S(3))}));
    }
    return pm;
}
}

NetworkListModel::NetworkListModel(NetworkService *net, QObject *parent) : QAbstractTableModel(parent), m_net(net)
{
    connect(net, &NetworkService::networkChanged, this, &NetworkListModel::update);
    connect(Colors::instance(), &Colors::changed, this, [this] {
        if (rowCount())
            emit dataChanged(index(0, 0), index(rowCount() - 1, ColumnCount - 1));
    });
    reload();
}

void NetworkListModel::reload()
{
    beginResetModel();
    m_nets.clear();
    const QList<NetworkStatus> all = m_net->networks();
    for (const NetworkTabInfo &t : networkTabs())   // in the order of the tabs
        for (const NetworkStatus &s : all)
            if (s.net == t.net && s.net != Net::Unknown)
                m_nets << s;
    endResetModel();
}

void NetworkListModel::update(const NetworkStatus &st)
{
    for (int i = 0; i < m_nets.size(); ++i)
        if (m_nets.at(i).net == st.net) {
            m_nets[i] = st;
            emit dataChanged(index(i, 0), index(i, ColumnCount - 1));
            return;
        }
    reload();
}

QModelIndex NetworkListModel::indexOf(Net n) const
{
    for (int i = 0; i < m_nets.size(); ++i)
        if (m_nets.at(i).net == n)
            return index(i, 0);
    return {};
}

void NetworkListModel::setReachNotes(const QList<ReachNote> &notes)
{
    QHash<Net, ReachNote> fresh;
    for (const ReachNote &n : notes)
        fresh.insert(n.net, n);
    const QHash<Net, ReachNote> before = m_reach;
    m_reach = fresh;
    for (int i = 0; i < m_nets.size(); ++i) {
        const ReachNote a = before.value(m_nets.at(i).net), b = fresh.value(m_nets.at(i).net);
        if (a.rowWords != b.rowWords || a.tip != b.tip)
            emit dataChanged(index(i, 0), index(i, ColumnCount - 1));
    }
}

QVariant NetworkListModel::headerData(int section, Qt::Orientation o, int role) const
{
    if (o != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    switch (section) {
    case Network: return tr("Network");
    case State: return tr("State");
    //: Networks page, Overview: a column that says "firewalled" for a network whose port others cannot reach
    case Closed: return tr("Closed to others");
    default: return {};
    }
}

QVariant NetworkListModel::data(const QModelIndex &i, int role) const
{
    if (!i.isValid() || i.row() >= m_nets.size())
        return {};
    const NetworkStatus &s = m_nets.at(i.row());
    const bool enabled = m_net->isEnabled(s.net);
    const bool closed = enabled && s.state == ConnState::Connected && m_reach.contains(s.net);
    switch (role) {
    case Qt::DisplayRole:
        switch (i.column()) {
        case Network: return s.net == Net::Ed3k ? QObject::tr("ed3k (preview)") : netName(s.net);
        case State: return oneLine(networkTextWithoutAddresses(m_net, s.net, ServerModel::networkStateText(s, enabled)));
        case Closed: return closed ? oneLine(coreText(m_reach.value(s.net).rowWords)) : QString();
        default: return {};
        }
    case Qt::ToolTipRole: return closed ? QVariant(coreText(m_reach.value(s.net).tip)) : QVariant();
    case Qt::DecorationRole: return i.column() == Network ? QVariant(box(enabled, color(keys::colors::ListText))) : QVariant();
    case Qt::ForegroundRole: return ServerModel::stateColor(enabled ? s.state : ConnState::Disabled);
    case IdRole: return netName(s.net);
    case KindRole: return 0;
    default: return {};
    }
}

} // namespace mx::ui

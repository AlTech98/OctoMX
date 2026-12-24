// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "I2P" of the Networks page (docs/designs/network-maps/i2p.md): the tunnels of the router and the
// routers it knows over the last hour, and the addresses inside I2P this program uses. No other router is named: the
// router of OctoMX does not tell which ones it uses.
#include <algorithm>

#include "mx/maps/i2p_map.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/format.h"
#include "ui/kit/widgets.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/maps/network_view.h"

#include <QtCore/QDateTime>

namespace mx::ui {

namespace {
namespace fig = i2pmap::figure;
namespace cnt = i2pmap::counter;

// an address inside I2P is 52 letters long: the first 8 (Copy Address gives all). A name stays as it is
QString shortAddress(const QString &a)
{
    return a.endsWith(QLatin1String(".b32.i2p")) && a.size() > 20 ? a.left(8) + QStringLiteral("...") : a;
}

// a line needs two values
bool hasLine(const MapHistory &h, QLatin1String name)
{
    const QList<qint64> v = h.values.value(name);
    return std::count_if(v.begin(), v.end(), [](qint64 x) { return x >= 0; }) > 1;
}

class I2pView : public NetworkView {
public:
    using NetworkView::NetworkView;

    QList<RowColumn> columns() const override
    {
        const auto rowColor = [](const NetRow &r) {
            return r.node.kind == i2pmap::Contact ? color(keys::colors::ServerConnected) : QColor();
        };
        RowColumn address = columns::address(170);
        address.text = [](const NetRow &r) { return shownAddress(shortAddress(r.node.address)); };
        RowColumn kind;
        kind.title = QObject::tr("Kind");
        kind.width = 130;
        kind.text = [](const NetRow &r) { return r.node.kind == i2pmap::Contact ? QObject::tr("OctoMX user") : QObject::tr("Tracker"); };
        RowColumn direction;
        direction.title = QObject::tr("Direction");
        direction.width = 90;
        direction.text = [](const NetRow &r) {
            return r.node.kind != i2pmap::Contact ? QString() : r.node.inbound ? QObject::tr("Incoming") : QObject::tr("Outgoing");
        };
        RowColumn state;
        state.title = QObject::tr("State");
        state.width = 260;
        state.fill = true;
        state.text = [](const NetRow &r) {
            if (r.node.kind != i2pmap::Contact) return QObject::tr("Named in Settings, for torrents over I2P");
            //: I2P tab: a user of the OctoMX network linked over I2P. %1: date and time
            return r.node.since > 0 ? QObject::tr("Linked since %1").arg(fmt::dateTime(QDateTime::fromMSecsSinceEpoch(r.node.since))) : QObject::tr("Linked");
        };
        state.sort = [](const NetRow &r) { return QVariant(r.node.since); };
        QList<RowColumn> l{address, kind, direction, state};
        for (RowColumn &c : l) c.color = rowColor;
        return l;
    }

    QWidget *createPanes(QWidget *parent) override
    {
        auto *split = new ProportionalSplitter(Qt::Horizontal, parent);
        split->setObjectName(QStringLiteral("i2pCharts"));
        m_tunnels = new MapCanvas;
        m_tunnels->setObjectName(QStringLiteral("i2pTunnels"));
        m_tunnels->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) {
            mapdraw::history(&p, r, m_history, {{cnt::Transit, QString(keys::colors::TransferComplete)},
                                                {cnt::In, QString(keys::colors::Available)},
                                                {cnt::Out, QString(keys::colors::TransferConnecting)}});
            hits << MapHit{QString(), QRectF(r), tunnelTip()};
        });
        auto *tunnels = new MapPane(QObject::tr("Tunnels, last hour"), m_tunnels, split);
        tunnels->setLegend({{QString(keys::colors::Available), QObject::tr("to you")},
                            {QString(keys::colors::TransferConnecting), QObject::tr("from you")},
                            {QString(keys::colors::TransferComplete), QObject::tr("passed on for others")}});
        m_routers = new MapCanvas;
        m_routers->setObjectName(QStringLiteral("i2pRouters"));
        m_routers->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) {
            mapdraw::history(&p, r, m_history, {{cnt::Routers, QString(keys::colors::TransferComplete)}});
            hits << MapHit{QString(), QRectF(r), routerTip()};
        });
        auto *routers = new MapPane(QObject::tr("Known routers, last hour"), m_routers, split);
        split->addWidget(tunnels);
        split->addWidget(routers);
        split->setStretchFactor(0, 3);
        split->setStretchFactor(1, 2);
        split->setSizes({600, 400});
        addCanvas(m_tunnels, false);
        addCanvas(m_routers, false);
        return split;
    }

    void showMap(const NetworkMap &map, const MapHistory &history) override
    {
        m_map = map;
        m_history = history;
        if (!map.figures.isEmpty()) {            // switched off: the tab said so
            const bool own = map.figures.value(fig::OwnRouter).toBool();
            const QString none = own ? QObject::tr("Your own router shows its tunnels itself.")
                                     : QObject::tr("The charts fill while the I2P router runs.");
            m_tunnels->setMessage(own || !(hasLine(history, cnt::In) || hasLine(history, cnt::Out)) ? none : QString());
            m_routers->setMessage(own || !hasLine(history, cnt::Routers) ? none : QString());
        }
        redraw();
    }

    QString headerWords(const NetworkMap &map) const override
    {
        QStringList l;
        if (map.figures.contains(fig::Routers))
            l << QObject::tr("routers known: %1").arg(fmt::number(map.figures.value(fig::Routers).toLongLong()));
        const int reach = map.figures.value(fig::Reach).toInt();
        if (reach == i2pmap::Firewalled) l << coreText(QStringLiteral("firewalled"));
        else if (reach == i2pmap::Proxy) l << QObject::tr("through a proxy");
        if (map.figures.contains(fig::Down) && map.figures.contains(fig::Up))
            //: I2P tab, the traffic of the router: "9.2 KB/s in, 8.1 KB/s out"
            l << QObject::tr("%1 in, %2 out").arg(fmt::rateLong(map.figures.value(fig::Down).toLongLong()), fmt::rateLong(map.figures.value(fig::Up).toLongLong()));
        return l.join(QStringLiteral(", "));
    }

private:
    QString now(QLatin1String name) const
    {
        const QVariant v = m_map.figures.value(name);
        return v.isValid() ? fmt::number(v.toLongLong()) : QStringLiteral("?");
    }
    QString tunnelTip() const
    {
        QStringList l{QObject::tr("Now: %1 to you, %2 from you, %3 passed on for others").arg(now(fig::In), now(fig::Out), now(fig::Transit)),
                      QObject::tr("A tunnel is a way through several other routers. Those the router keeps for itself are counted too."),
                      QObject::tr("Passed on is the traffic of others through your router. That is normal in I2P: it is encrypted, and nobody can read it here.")};
        if (m_map.figures.contains(fig::Passed))
            l << QObject::tr("Passed on since the router started: %1").arg(fmt::size(m_map.figures.value(fig::Passed).toLongLong()));
        return l.join(QLatin1Char('\n'));
    }
    QString routerTip() const
    {
        return QObject::tr("Now: %1 routers").arg(now(fig::Routers)) + QLatin1Char('\n')
             + QObject::tr("The other computers of the I2P network your router has heard of. It needs some to build tunnels; above some hundreds more of them make nothing better.");
    }

    NetworkMap m_map;
    MapHistory m_history;
    MapCanvas *m_tunnels = nullptr, *m_routers = nullptr;
};
} // namespace

bool i2pTabReady() { return true; }

NetworkView *createI2pView(NetworkTab *tab) { return new I2pView(tab); }

} // namespace mx::ui

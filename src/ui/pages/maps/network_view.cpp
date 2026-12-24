// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/pages/maps/network_view.h"

#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/networks/network_tab.h"

namespace mx::ui {

namespace columns {
RowColumn name(int width)
{
    RowColumn c;
    c.title = QObject::tr("Name");
    c.width = width;
    c.text = &ServerModel::rowName;
    return c;
}

RowColumn address(int width)
{
    RowColumn c;
    c.title = QObject::tr("Address");
    c.width = width;
    c.text = &ServerModel::rowAddress;
    return c;
}

RowColumn state(int width)
{
    RowColumn c;
    c.title = QObject::tr("State");
    c.width = width;
    c.fill = true;
    c.text = [](const NetRow &r) { return r.hasServer ? ServerModel::serverStatusText(r.server) : QString(); };
    return c;
}
} // namespace columns

NetworkView::NetworkView(NetworkTab *tab) : QObject(tab), m_tab(tab) {}

mx::Core *NetworkView::core() const { return m_tab->core(); }

QList<RowColumn> NetworkView::columns() const
{
    return {columns::name(), columns::address(), columns::state()};
}

void NetworkView::addCanvas(MapCanvas *canvas, bool rows)
{
    m_canvases << canvas;
    if (!rows)
        return;
    m_rowCanvases << canvas;
    connect(canvas, &MapCanvas::picked, m_tab, &NetworkTab::selectNode);
    connect(canvas, &MapCanvas::activated, m_tab, &NetworkTab::goToNode);
    connect(canvas, &MapCanvas::menuAt, m_tab, &NetworkTab::showNodeMenu);
}

void NetworkView::showSelection(const QString &id)
{
    for (const QPointer<MapCanvas> &c : std::as_const(m_rowCanvases))
        if (c) c->setSelected(id);
}

void NetworkView::showMessage(const QString &text)
{
    for (const QPointer<MapCanvas> &c : std::as_const(m_canvases))
        if (c) c->setMessage(text);
}

bool networkTabReady(Net n)
{
    return n == Net::Http ? httpTabReady() : n == Net::Unknown ? i2pTabReady() : true;
}

void NetworkView::redraw()
{
    for (const QPointer<MapCanvas> &c : std::as_const(m_canvases))
        if (c) c->refresh();
}

NetworkView *createNetworkView(Net n, NetworkTab *tab)
{
    switch (n) {
    case Net::Overlay: return createOctomxView(tab);
    case Net::BitTorrent: return createBittorrentView(tab);
    case Net::ED2K: return createEd2kView(tab);
    case Net::Kad: return createKadView(tab);
    case Net::Gnutella: return createGnutellaView(tab);
    case Net::Soulseek: return createSoulseekView(tab);
    case Net::Ed3k: return createEd3kView(tab);
    case Net::Rats: return createRatsView(tab);
    case Net::Web: return createWebView(tab);
    case Net::Http: return createHttpView(tab);
    case Net::Unknown: return createI2pView(tab);
    }
    return new NetworkView(tab);
}

} // namespace mx::ui

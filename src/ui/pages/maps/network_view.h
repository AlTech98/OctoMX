// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] What one network adds to the common frame of its tab (ui/pages/networks/network_tab.h): the columns of the
// list, the panes of its map, entries of the menu. One file per network: view_<network>.cpp.
//
// The tab calls: columns() once; createPanes() once, when the core has a map for the network; then showMap() whenever the
// map or its history changed (only while the tab is on the screen) and showSelection() when a row was selected.
#pragma once

#include <QtCore/QObject>
#include <QtCore/QPointer>

#include "mx/network_map.h"
#include "ui/models/server_model.h"

class QMenu;
class QWidget;

namespace mx {
class Core;
}

namespace mx::ui {

class MapCanvas;
class NetworkTab;

class NetworkView : public QObject {
    Q_OBJECT
public:
    explicit NetworkView(NetworkTab *tab);
    NetworkTab *tab() const { return m_tab; }
    mx::Core *core() const;

    // default: Name, Address, State (what the list of servers always showed)
    virtual QList<RowColumn> columns() const;
    // the panes above the list, in splitters (kit ProportionalSplitter); nullptr: this network has no map here
    virtual QWidget *createPanes(QWidget *parent) { Q_UNUSED(parent) return nullptr; }
    virtual void showMap(const mx::NetworkMap &map, const mx::MapHistory &history) { Q_UNUSED(map) Q_UNUSED(history) }
    // a row (or nothing: empty) was selected in the list. Default: a ring on every registered canvas
    virtual void showSelection(const QString &id);
    // instead of the picture on every registered canvas (the network is off); empty = the picture again
    virtual void showMessage(const QString &text);
    void redraw();                           // every registered canvas again
    // whether a node of the map is a row of the tab's list (default: yes)
    virtual bool nodeHasRow(const mx::MapNode &node) const { Q_UNUSED(node) return true; }
    // words after the network's own state in the header ("about 418 000 users"); empty = none
    virtual QString headerWords(const mx::NetworkMap &map) const { Q_UNUSED(map) return {}; }
    // more entries for the menu of these rows, before "Hide Addresses". Every entry follows kit/selection_menu.h
    virtual void extendMenu(QMenu *menu, const QList<NetRow> &rows) { Q_UNUSED(menu) Q_UNUSED(rows) }

protected:
    // clicks, double clicks (the row, with the keyboard on the list; nothing is connected) and menus of the canvas go
    // to the list of the tab. Canvases whose ids are no rows are only
    // registered for showMessage() with rows = false
    void addCanvas(MapCanvas *canvas, bool rows = true);
    QList<QPointer<MapCanvas>> m_canvases, m_rowCanvases;

private:
    NetworkTab *m_tab;
};

// the columns most networks start from
namespace columns {
RowColumn name(int width = 160);
RowColumn address(int width = 150);
RowColumn state(int width = 260);        // ServerModel::serverStatusText of a server; empty for a node
}

// one function per network, each in its view_<network>.cpp
NetworkView *createOctomxView(NetworkTab *tab);
NetworkView *createBittorrentView(NetworkTab *tab);
NetworkView *createEd2kView(NetworkTab *tab);
NetworkView *createKadView(NetworkTab *tab);
NetworkView *createGnutellaView(NetworkTab *tab);
NetworkView *createSoulseekView(NetworkTab *tab);
NetworkView *createEd3kView(NetworkTab *tab);
NetworkView *createRatsView(NetworkTab *tab);
NetworkView *createWebView(NetworkTab *tab);
NetworkView *createHttpView(NetworkTab *tab);
NetworkView *createI2pView(NetworkTab *tab);
NetworkView *createNetworkView(mx::Net n, NetworkTab *tab);
// HTTP and I2P have no servers: their tab comes when their view has something to show (view_http.cpp, view_i2p.cpp)
bool httpTabReady();
bool i2pTabReady();
bool networkTabReady(mx::Net n);

} // namespace mx::ui

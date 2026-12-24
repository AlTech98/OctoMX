// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: the list of one network's tab on the Networks page (docs/designs/network-maps/tabs.md): one row per
// server, bootstrap node, peer or index the network reports (NetworkService::servers) and, [maps-1], per node of its
// map. A server and a node with the same id are one row. Rows coloured by connection state.
#pragma once

#include <QtCore/QAbstractTableModel>
#include <QtCore/QHash>
#include <QtCore/QSet>

#include <functional>

#include <QtGui/QColor>

#include "mx/diagnostics.h"
#include "mx/network_map.h"
#include "mx/types.h"

namespace mx {
class NetworkService;
}

namespace mx::ui {

struct NetRow {
    QString id;
    bool hasServer = false;
    bool hasNode = false;
    mx::ServerEntry server;      // when hasServer
    mx::MapNode node;            // when hasNode
};

// a column of the list. text: what it shows; sort: what it is sorted by (empty = the text); color: empty = the row's
struct RowColumn {
    QString title;
    int width = 100;             // design pixels
    bool right = false;          // numbers
    bool fill = false;           // takes the room that is left
    std::function<QString(const NetRow &)> text;
    std::function<QVariant(const NetRow &)> sort;
    std::function<QColor(const NetRow &)> color;
};

class ServerModel : public QAbstractTableModel {
    Q_OBJECT
public:
    ServerModel(mx::NetworkService *net, mx::Net n, QObject *parent = nullptr);

    void setColumns(const QList<RowColumn> &columns);
    // which nodes of the map get a row (default: all)
    void setNodeFilter(std::function<bool(const mx::MapNode &)> f) { m_nodeFilter = std::move(f); }
    void setNodes(const QList<mx::MapNode> &nodes);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override { return parent.isValid() ? 0 : int(m_rows.size()); }
    int columnCount(const QModelIndex &parent = QModelIndex()) const override { return parent.isValid() ? 0 : int(m_columns.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;

    NetRow rowAt(const QModelIndex &i) const { return i.isValid() ? m_rows.value(i.row()) : NetRow(); }
    QModelIndex indexOf(const QString &id) const;
    const QList<NetRow> &rows() const { return m_rows; }

    static QString serverStatusText(const mx::ServerEntry &e);
    static QColor stateColor(mx::ConnState s);
    static QString rowName(const NetRow &r);       // the server's or the node's name, in one line
    static QString rowAddress(const NetRow &r);    // hidden while Hide Addresses is on
    static QString networkRowText(const mx::NetworkStatus &s, bool enabled);
    // [fw-ui] the same, with the words a connected network whose port is closed adds ("firewalled")
    static QString networkRowText(const mx::NetworkStatus &s, bool enabled, const mx::ShownText &reachWords);
    // the same without the name in front: the state of a tab and of a row of Overview
    static QString networkStateText(const mx::NetworkStatus &s, bool enabled, const mx::ShownText &reachWords = {});

public slots:
    void reload();               // the servers again

private:
    void merge();
    mx::NetworkService *m_net;
    mx::Net m_of;
    QList<RowColumn> m_columns;
    QList<mx::ServerEntry> m_servers;
    QList<mx::MapNode> m_nodes;
    std::function<bool(const mx::MapNode &)> m_nodeFilter;
    QList<NetRow> m_rows;
};

// ui/networkMapHideAddresses: addresses and IDs are not shown on the Networks page (somebody shares a screenshot)
bool hideAddresses();
void setHideAddresses(bool on);
QString shownAddress(const QString &address);    // the address, or "hidden"
// a text that can name a server by its address, with each of these addresses (also without its port) as "hidden"
QString withoutAddresses(const QString &text, const QStringList &addresses);
QString networkTextWithoutAddresses(const mx::NetworkService *net, mx::Net n, const QString &text);   // those of its servers

} // namespace mx::ui

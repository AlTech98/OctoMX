// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: model of the "Other Protocol Networks" list (UI_SPEC §3.1.2 / §8.2): one top-level
// row per network ("[eD2k]  Ready (512341 users, ...)"), its servers / bootstrap nodes as children
// ("[eMule Security No1]  45.82.80.155:5687  Ready (...)"). Rows coloured by connection state.
#pragma once

#include <QtCore/QAbstractItemModel>

#include <QtCore/QHash>

#include "mx/diagnostics.h"
#include "mx/types.h"

namespace mx {
class NetworkService;
}

namespace mx::ui {

class ServerModel : public QAbstractItemModel {
    Q_OBJECT
public:
    explicit ServerModel(mx::NetworkService *net, QObject *parent = nullptr);

    QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override { Q_UNUSED(parent); return 1; }
    QVariant data(const QModelIndex &index, int role) const override;

    bool isNetworkRow(const QModelIndex &i) const { return i.isValid() && i.internalId() == 0; }
    mx::Net netAt(const QModelIndex &i) const;
    mx::ServerEntry serverAt(const QModelIndex &i) const;   // invalid net for network rows
    QModelIndex indexOfNet(mx::Net n) const;

    static QString serverStatusText(const mx::ServerEntry &e);
    static QString networkRowText(const mx::NetworkStatus &s, bool enabled);
    // [fw-ui] the same, with the words a connected network whose port is closed adds ("firewalled")
    static QString networkRowText(const mx::NetworkStatus &s, bool enabled, const mx::ShownText &reachWords);
    // [fw-ui] what the Connection Test knows of the networks that others cannot reach (DiagnosticsService::reachNotes):
    // the words in their rows and the rows' tool tips
    void setReachNotes(const QList<mx::ReachNote> &notes);
    mx::ReachNote reachNote(mx::Net n) const { return m_reach.value(n); }

public slots:
    void reloadAll();

private:
    void reloadServers(mx::Net n);
    void updateNetwork(const mx::NetworkStatus &st);
    mx::NetworkService *m_net;
    QList<mx::NetworkStatus> m_nets;
    QList<QList<mx::ServerEntry>> m_servers;   // parallel to m_nets
    QHash<mx::Net, mx::ReachNote> m_reach;     // [fw-ui]
};

} // namespace mx::ui

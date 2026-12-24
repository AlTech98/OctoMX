// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The list of Overview on the Networks page: one row per network with its switch, its state and whether it is
// closed to others.
#pragma once

#include <QtCore/QAbstractTableModel>
#include <QtCore/QHash>

#include "mx/diagnostics.h"
#include "mx/types.h"

namespace mx {
class NetworkService;
}

namespace mx::ui {

class NetworkListModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Network = 0, State, Closed, ColumnCount };
    explicit NetworkListModel(mx::NetworkService *net, QObject *parent = nullptr);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override { return parent.isValid() ? 0 : int(m_nets.size()); }
    int columnCount(const QModelIndex &parent = QModelIndex()) const override { return parent.isValid() ? 0 : ColumnCount; }
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;
    mx::Net netAt(const QModelIndex &i) const { return i.isValid() && i.row() < m_nets.size() ? m_nets.at(i.row()).net : mx::Net::Unknown; }
    QModelIndex indexOf(mx::Net n) const;
    // [fw-ui] the networks that others cannot reach (DiagnosticsService::reachNotes)
    void setReachNotes(const QList<mx::ReachNote> &notes);

public slots:
    void reload();

private:
    void update(const mx::NetworkStatus &st);
    mx::NetworkService *m_net;
    QList<mx::NetworkStatus> m_nets;
    QHash<mx::Net, mx::ReachNote> m_reach;
};

} // namespace mx::ui

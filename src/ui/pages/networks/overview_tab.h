// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The first tab of the Networks page (docs/designs/network-maps/tabs.md): what belongs to no single network
// (the state of all, Connect / Disconnect, Connection Test, I2P, screen name, connection type) and the list of networks.
#pragma once

#include <QtWidgets/QWidget>

#include "mx/diagnostics.h"
#include "mx/types.h"

class QButtonGroup;
class QLabel;
class QRadioButton;

namespace mx {
class Core;
}

namespace mx::ui {

class MxListView;
class NetworkListModel;
class NetworksPage;
class PushButton;
class StaticText;
class StatusIndicator;

class OverviewTab : public QWidget {
    Q_OBJECT
public:
    explicit OverviewTab(NetworksPage *page, QWidget *parent = nullptr);
    MxListView *list() const { return m_list; }
    NetworkListModel *model() const { return m_model; }
    void refreshStatus();                                     // lamp, headline and buttons
    void setI2pText(const QString &text);
    void setReachNotes(const QList<mx::ReachNote> &notes);    // [fw-ui] the detail line and the column of the list
    void saveState();
    void showMenu(const QModelIndex &viewIndex, const QPoint &globalPos);

signals:
    void openNetwork(mx::Net n);

protected:
    void resizeEvent(QResizeEvent *) override;

private:
    mx::Core *core() const;
    void changeScreenName();
    QList<mx::Net> selectedNets() const;
    NetworksPage *m_page;
    StatusIndicator *m_lamp;
    QLabel *m_headline;
    StaticText *m_detail, *m_i2p, *m_nameLabel, *m_name, *m_typeLabel;
    PushButton *m_connect, *m_disconnect, *m_connTest, *m_change;
    QRadioButton *m_primary, *m_secondary;
    MxListView *m_list;
    NetworkListModel *m_model;
};

} // namespace mx::ui

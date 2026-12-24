// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: the Networks page (UI_SPEC 8.2, docs/designs/network-maps/tabs.md).
//   the tab "Overview" (networks/overview_tab.h): the state of all networks, Connect / Disconnect, Connection Test,
//     I2P, screen name, connection type, the list of networks.
//   [maps-1] one tab per network (networks/network_tab.h): its state, its controls, its map, its servers or peers.
// The page has the strip of tabs, what is asked once for all of them (state, reachability) and the calls of other files.
#pragma once

#include <QtCore/QHash>

#include <functional>

#include "mx/diagnostics.h"
#include "mx/types.h"
#include "ui/pages/page.h"

class QStackedWidget;
class QTimer;

namespace mx::ui {

class MxListView;
class NetworkTab;
class OverviewTab;
class ServerMessagesWindow;
class TabStrip;

class StatusIndicator : public QWidget {
    Q_OBJECT
public:
    explicit StatusIndicator(QWidget *parent = nullptr);
    void setState(int s);   // 0 = red (not connected), 1 = yellow (connecting), 2 = green (ready)
    int state() const { return m_state; }

protected:
    void paintEvent(QPaintEvent *) override;

private:
    int m_state = 0;
};

class NetworksPage : public Page {
    Q_OBJECT
public:
    NetworksPage(mx::Core *core, MainWindow *mw, QWidget *parent = nullptr);
    QStringList statusFields() const override;
    // the name of a tab: overview, octomx, bittorrent, ed2k, kad, gnutella, soulseek, ed3k, rats, web, http, i2p
    bool selectSubTab(const QString &name) override;
    QString currentTab() const;
    bool hasTab(mx::Net n) const { return tab(n); }
    NetworkTab *tab(mx::Net n) const;               // Unknown: I2P; nullptr: it has none
    OverviewTab *overview() const { return m_overview; }
    MxListView *networkList() const;                // of Overview
    MxListView *serverList(mx::Net n) const;        // of a network's tab
    void importList();                       // "Import .MET" -> NetworkService::importServerList
    void exportList();
    void findList();
    // "View Server Messages": one floating window per network / server (serverId empty = whole network)
    void viewServerMessages(mx::Net n, const QString &serverId);
    void setAddressesHidden(bool on);        // ui/networkMapHideAddresses
    void saveState() override;
    // tests: replaces the file dialog of Import .MET (the result text is kept instead of a message box)
    static std::function<QString(QWidget *)> s_importHook;
    QString lastImportMessage() const { return m_lastImportMessage; }
    // [iss-7] how often the status box was refreshed (tests: not while the page is hidden)
    int statusRefreshes() const { return m_statusRefreshes; }
    QStringList statusFieldTips() const override;   // [fw-ui]
    // [fw-ui] the networks others cannot reach, as the page shows them (tests)
    QList<mx::ReachNote> reachNotes() const { return m_reachNotes; }

protected:
    void resizeEvent(QResizeEvent *) override;
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;

private:
    int indexOf(const QString &tab) const;   // -1: there is none of this name
    void showCurrent();
    void refreshStatus();
    void refreshI2p();
    void refreshReach();       // [fw-ui] at most once a second (the Connection Test's evidence of every network)
    void applyReach();

    bool m_statusStale = true;   // [iss-7] a refresh was skipped while hidden
    bool m_onScreen = false;
    int m_statusRefreshes = 0;
    TabStrip *m_strip;
    QStackedWidget *m_stack;
    OverviewTab *m_overview;
    QList<NetworkTab *> m_tabs;          // the strip has Overview before them
    QHash<QString, ServerMessagesWindow *> m_msgWindows;
    QString m_lastImportMessage;
    QTimer *m_reachTimer = nullptr;      // [fw-ui]
    bool m_reachDirty = false;
    QList<mx::ReachNote> m_reachNotes;
};

} // namespace mx::ui

// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/pages/networks/network_tab.h"

#include <QtCore/QSortFilterProxyModel>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainter>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>

#include "mx/ed3k_links.h"
#include "mx/i2p.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/draw.h"
#include "ui/kit/fit_need.h"
#include "ui/kit/list_view.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/tips.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/models/roles.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks_page.h"

namespace mx::ui {

namespace {
// the colour of the network's state, as on its tab
class StateSquare : public QWidget {
public:
    using QWidget::QWidget;
    void setColor(const QColor &c)
    {
        if (m_color == c) return;
        m_color = c;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), m_color);
        draw::edge(&p, rect(), chrome::Text, chrome::Text);
    }

private:
    QColor m_color;
};

// the demo core has a map of I2P and no router: the map stands for one that is ready
I2pStatus i2pStatus(const NetworkService *s)
{
    if (const I2p *i = s->i2p()) return i->status();
    I2pStatus st;
    if (s->maps().contains(Net::Unknown)) {
        st.state = I2pStatus::Ready;
        st.text = MX_TT("Ready");
    }
    return st;
}
}

NetworkTab::NetworkTab(NetworksPage *page, const NetworkTabInfo &info, QWidget *parent)
    : QWidget(parent), m_page(page), m_info(info), m_can(networkActions(info.net))
{
    setObjectName(QStringLiteral("networkTab_") + key());
    const QString title = networkTabTitle(net());
    m_view = createNetworkView(net(), this);

    m_square = new StateSquare(this);
    m_state = new StaticText(QString(), this);
    m_state->setObjectName(QStringLiteral("networkState_") + key());
    if (net() != Net::Unknown) {   // I2P is switched on in its settings
        m_enabled = new QCheckBox(NetworksPage::tr("Enabled"), this);
        m_enabled->setObjectName(QStringLiteral("chkEnabled_") + key());
        m_enabled->setToolTip(tr("Use %1. Switched off, it connects to nobody, also after a restart").arg(title));
        connect(m_enabled, &QCheckBox::clicked, this, [this](bool on) { core()->network()->setEnabled(net(), on); });
        m_connect = button("btnNetConnect", NetworksPage::tr("Connect"), tr("Connect to %1; it is switched on if it was off").arg(title));
        connect(m_connect, &QPushButton::clicked, this, [this] { core()->network()->connectNetwork(net()); });
        m_disconnect = button("btnNetDisconnect", NetworksPage::tr("Disconnect"),
                              tr("Close the connections to %1, or stop trying to connect. It connects again when you press Connect or start OctoMX").arg(title));
        connect(m_disconnect, &QPushButton::clicked, this, [this] { core()->network()->disconnectNetwork(net()); });
    }
    m_settings = button("btnNetSettings", tr("Settings..."), tr("Open the settings of %1").arg(title));
    connect(m_settings, &QPushButton::clicked, this, [this] { m_page->mainWindow()->openSettings(QString::fromLatin1(m_info.settingsPage)); });
    m_pause = button("btnMapPause", tr("Pause"), tr("Keep the picture as it is now; press again to go on"));
    m_pause->setCheckable(true);
    m_pause->hide();
    connect(m_pause, &QPushButton::toggled, this, &NetworkTab::setPaused);

    using A = NetworkActions;
    if (m_can.can(A::ConnectRow)) {
        m_rowConnect = m_can.can(A::SwitchWords)
            ? button("btnSrvConnect", tr("Switch On"), tr("Use the selected indexes when you search"))
            : button("btnSrvConnect", tr("Connect Selected"), tr("Connect to the selected rows of the list now"));
        connect(m_rowConnect, &QPushButton::clicked, this, [this] { connectRows(selectedRows(), true); });
        m_actions << m_rowConnect;
    }
    if (m_can.can(A::DisconnectRow)) {
        m_rowDisconnect = m_can.can(A::SwitchWords)
            ? button("btnSrvDisconnect", tr("Switch Off"), tr("Do not ask the selected indexes when you search"))
            : button("btnSrvDisconnect", tr("Disconnect Selected"), tr("Close the connections to the selected rows of the list"));
        connect(m_rowDisconnect, &QPushButton::clicked, this, [this] { connectRows(selectedRows(), false); });
        m_actions << m_rowDisconnect;
    }
    if (m_can.can(A::Add)) {
        auto *b = button("btnSrvAdd", NetworksPage::tr("Add"),
                         m_can.can(A::AddByLink)        ? tr("Add a node by its ed3k:node link")
                         : net() == Net::ED2K           ? NetworksPage::tr("Add an eD2k server by address and port")
                         : net() == Net::BitTorrent     ? tr("Add a DHT node by address and port, or a tracker for all public torrents by its address")
                                                        : tr("Add a node of this network by address and port"));
        connect(b, &QPushButton::clicked, this, &NetworkTab::addServer);
        m_actions << b;
    }
    if (m_can.can(A::Edit)) {
        m_edit = button("btnSrvEdit", NetworksPage::tr("Edit"), NetworksPage::tr("Change the name, address or port of the selected server"));
        connect(m_edit, &QPushButton::clicked, this, &NetworkTab::editServer);
        m_actions << m_edit;
    }
    if (m_can.can(A::Remove)) {
        m_remove = button("btnSrvRemove", NetworksPage::tr("Remove"), NetworksPage::tr("Remove the selected server from the list"));
        connect(m_remove, &QPushButton::clicked, this, &NetworkTab::removeServer);
        m_actions << m_remove;
    }
    if (m_can.can(A::FindList)) {
        auto *b = new PushButton(NetworksPage::tr("Find .MET"), this);
        b->setObjectName(QStringLiteral("btnFindMet"));
        b->setToolTip(NetworksPage::tr("Download a fresh eD2k server list (server.met) from an address you choose"));
        connect(b, &QPushButton::clicked, m_page, &NetworksPage::findList);
        m_actions << b;
    }
    if (m_can.can(A::ImportList)) {
        const bool ed3k = net() == Net::Ed3k;
        auto *b = new PushButton(ed3k ? tr("Import Nodes") : NetworksPage::tr("Import .MET"), this);
        b->setObjectName(ed3k ? QStringLiteral("btnImportNodes") : QStringLiteral("btnImportMet"));
        b->setToolTip(ed3k ? tr("Add the nodes of an .ed3knod file on this computer")
                           : NetworksPage::tr("Add the eD2k servers of a server.met file on this computer"));
        connect(b, &QPushButton::clicked, m_page, &NetworksPage::importList);
        m_actions << b;
    }
    if (m_can.can(A::ExportList)) {
        auto *b = new PushButton(NetworksPage::tr("Export .MET"), this);
        b->setObjectName(QStringLiteral("btnExportMet"));
        b->setToolTip(NetworksPage::tr("Save the eD2k server list as a server.met file, for another program or computer"));
        connect(b, &QPushButton::clicked, m_page, &NetworksPage::exportList);
        m_actions << b;
    }

    m_split = new ProportionalSplitter(Qt::Vertical, this);
    m_split->setObjectName(QStringLiteral("networkSplitter_") + key());
    m_list = new MxListView(m_split);
    m_list->setObjectName(QStringLiteral("serverList_") + key());
    m_list->setFilterEnabled(true);
    m_model = new ServerModel(core()->network(), net(), this);
    const QList<RowColumn> cols = m_view->columns();
    m_model->setColumns(cols);
    m_model->setNodeFilter([this](const MapNode &n) { return m_view->nodeHasRow(n); });
    m_proxy = new QSortFilterProxyModel(this);
    m_proxy->setSourceModel(m_model);
    m_proxy->setSortRole(SortRole);
    // a third click on a header takes the arrow away: the order in which the network reports them
    m_list->header()->setSortIndicatorClearable(true);
    m_list->header()->setSortIndicator(-1, Qt::AscendingOrder);
    m_list->setModel(m_proxy);
    QList<int> widths, fill;
    for (int i = 0; i < cols.size(); ++i) {
        widths << cols.at(i).width;
        if (cols.at(i).fill) fill << i;
    }
    m_list->setDefaultColumnWidths(widths);
    if (!fill.isEmpty()) m_list->setFillColumns(fill);
    m_list->setStateKey(core()->settings(), QStringLiteral("network_") + key());
    m_list->setMinimumHeight(MxListView::headerHeightFor(m_list->header()->font()) + 5 * m_list->rowHeight() + S(4));
    m_split->addWidget(m_list);
    m_split->setCollapsible(0, false);

    connect(m_list, &MxListView::contextMenuAt, this, &NetworkTab::showMenu);
    if (m_can.can(A::Remove))
        connect(m_list, &MxListView::deleteRequested, this, &NetworkTab::removeServer);   // [qa-1] Del
    connect(m_list, &MxListView::rowActivated, this, [this](const QModelIndex &vi) {
        const NetRow r = m_model->rowAt(m_list->mapToSource(vi));
        if (r.hasServer && rowCan(net(), A::ConnectRow, r.server))
            core()->network()->connectServer(net(), r.server.id);
    });
    connect(m_list->selectionModel(), &QItemSelectionModel::selectionChanged, this, &NetworkTab::selectionChanged);
    connect(m_model, &QAbstractItemModel::dataChanged, this, &NetworkTab::enableButtons);

    connect(core()->network(), &NetworkService::serversChanged, this, [this](Net n) {
        if (m_shown && (n == net() || n == Net::Unknown) && net() != Net::Unknown) m_model->reload();
    });
    connect(core()->network(), &NetworkService::networkMapChanged, this, [this](Net n) {
        if (m_shown && !m_paused && n == net()) applyMap();
    });
    connect(Colors::instance(), &Colors::changed, this, &NetworkTab::refreshState);
    enableButtons();
}

mx::Core *NetworkTab::core() const { return m_page->core(); }

PushButton *NetworkTab::button(const char *name, const QString &text, const QString &tip)
{
    auto *b = new PushButton(text, this);
    b->setObjectName(QString::fromLatin1(name) + QLatin1Char('_') + key());
    b->setToolTip(tip);
    return b;
}

// ------------------------------------------------------------------------------------ on the screen

void NetworkTab::setShown(bool on)
{
    if (m_shown == on)
        return;
    m_shown = on;
    NetworkService *s = core()->network();
    if (!on) {
        s->watchMaps({});
        return;
    }
    ensurePanes();
    refreshState();
    if (net() != Net::Unknown)
        m_model->reload();
    if (m_panes && !m_paused) {
        s->watchMaps({net()});
        applyMap();
    }
}

void NetworkTab::ensurePanes()
{
    // asked when the tab is opened: the core has its networks only after it started
    if (m_panes || !core()->network()->maps().contains(net()))
        return;
    m_panes = m_view->createPanes(m_split);
    if (!m_panes)
        return;
    m_split->insertWidget(0, m_panes);
    m_split->setCollapsible(0, true);
    m_split->setCollapsible(1, false);
    m_split->setStretchFactor(0, 3);
    m_split->setStretchFactor(1, 2);
    m_panes->show();
    const QByteArray st = core()->settings()->value(keys::ui::splitterKey(m_split->objectName())).toByteArray();
    if (st.isEmpty() || !m_split->restoreState(st))
        m_split->setSizes({S(300), S(200)});
    connect(m_split, &QSplitter::splitterMoved, this, &NetworkTab::saveState);
    m_pause->show();
    layoutAll();
}

void NetworkTab::saveState()
{
    m_list->saveState();
    if (m_panes)
        core()->settings()->setValue(keys::ui::splitterKey(m_split->objectName()), m_split->saveState());
}

void NetworkTab::setPaused(bool on)
{
    m_paused = on;
    m_pause->setText(on ? tr("Go On") : tr("Pause"));
    if (!m_shown || !m_panes)
        return;
    core()->network()->watchMaps(on ? QSet<Net>() : QSet<Net>{net()});
    if (!on)
        applyMap();
}

void NetworkTab::applyMap()
{
    if (!m_panes)
        return;
    NetworkService *s = core()->network();
    const NetworkMap map = s->networkMap(net());
    m_model->setNodes(map.nodes);
    const bool off = net() == Net::Unknown ? i2pStatus(s).state == I2pStatus::Off : !s->isEnabled(net());
    //: Networks page, in place of a network's map. %1: "Kad"
    m_view->showMessage(off ? tr("%1 is switched off.").arg(networkTabTitle(net())) : QString());
    m_view->showMap(map, s->mapHistory(net()));
    refreshState();
}

// ------------------------------------------------------------------------------------------- header

void NetworkTab::setReachNote(const ReachNote &note)
{
    m_reach = note;
    refreshState();
}

QString NetworkTab::stateText() const { return m_state->text(); }

void NetworkTab::refreshState()
{
    NetworkService *s = core()->network();
    QString text, tip;
    ConnState state = ConnState::Disabled;
    if (net() == Net::Unknown) {
        const I2pStatus st = i2pStatus(s);
        state = st.state == I2pStatus::Ready ? ConnState::Connected : st.state == I2pStatus::Starting ? ConnState::Connecting
              : st.state == I2pStatus::Error ? ConnState::Error : ConnState::Disabled;
        text = coreText(st.text);
    } else {
        const NetworkStatus st = s->status(net());
        const bool on = s->isEnabled(net());
        state = on ? st.state : ConnState::Disabled;
        text = ServerModel::networkStateText(st, on, m_reach.rowWords);
        if (on && st.state == ConnState::Connected)
            tip = coreText(m_reach.tip);
        m_enabled->setChecked(on);
        const bool up = on && (st.state == ConnState::Connected || st.state == ConnState::Connecting);
        m_connect->setEnabled(!up);
        m_disconnect->setEnabled(up);
    }
    if (m_panes && state == ConnState::Connected) {
        const QString more = m_view->headerWords(s->networkMap(net()));
        if (!more.isEmpty()) text += QStringLiteral(", ") + more;
    }
    text = networkTextWithoutAddresses(s, net(), text);
    m_color = ServerModel::stateColor(state);
    static_cast<StateSquare *>(m_square)->setColor(m_color);
    m_state->setText(text);
    m_state->setToolTip(tip.isEmpty() ? text : text + QLatin1Char('\n') + tip);
}

void NetworkTab::redraw()
{
    m_list->viewport()->update();
    if (m_shown && !m_paused) applyMap();
    else m_view->redraw();
}

void NetworkTab::resizeEvent(QResizeEvent *) { layoutAll(); }

void NetworkTab::layoutAll()
{
    // the header, from the right: a button is at least as wide as its text
    int x = width() - S(2);
    auto put = [&](PushButton *b, int design) {
        if (!b || b->isHidden()) return;
        const int w = qMax(S(design), buttonNeed(b));
        x -= w;
        b->setGeometry(x, S(4), w, S(21));
        x -= S(2);
    };
    put(m_pause, 60);
    put(m_settings, 76);
    put(m_disconnect, 76);
    put(m_connect, 76);
    if (m_enabled) {
        const int w = m_enabled->sizeHint().width() + S(4);
        x -= w + S(4);
        m_enabled->setGeometry(x, S(6), w, S(16));
    }
    m_square->setGeometry(S(6), S(9), S(11), S(11));
    m_state->setGeometry(S(22), S(8), qMax(0, x - S(22) - S(6)), S(14));
    int y = S(29);
    if (!m_actions.isEmpty()) {
        int bx = S(2);
        for (int i = 0; i < m_actions.size(); ++i) {
            PushButton *b = m_actions.at(i);
            const int w = qMax(S(60), buttonNeed(b) + S(8));
            if (bx > S(2) && bx + w > width() - S(2)) {   // a long translation in a narrow window
                bx = S(2);
                y += S(23);
            }
            b->setGeometry(bx, y, w, S(21));
            bx += w;
        }
        y += S(25);
    }
    m_split->setGeometry(0, y, width(), qMax(0, height() - y));
}

// --------------------------------------------------------------------------------------------- list

QList<NetRow> NetworkTab::selectedRows() const
{
    QList<NetRow> l;
    for (const QModelIndex &i : m_list->selectedSourceRows())
        l << m_model->rowAt(i);
    return l;
}

void NetworkTab::enableButtons()
{
    const QList<NetRow> rows = selectedRows();
    auto any = [&](NetworkActions::Action a) {
        for (const NetRow &r : rows)
            if (r.hasServer && rowCan(net(), a, r.server)) return true;
        return false;
    };
    if (m_rowConnect) m_rowConnect->setEnabled(any(NetworkActions::ConnectRow));
    if (m_rowDisconnect) m_rowDisconnect->setEnabled(any(NetworkActions::DisconnectRow));
    if (m_edit) m_edit->setEnabled(rows.size() == 1 && any(NetworkActions::Edit));
    if (m_remove) m_remove->setEnabled(any(NetworkActions::Remove));
}

void NetworkTab::selectionChanged()
{
    enableButtons();
    const QList<NetRow> rows = selectedRows();
    m_view->showSelection(rows.size() == 1 ? rows.first().id : QString());
}

void NetworkTab::selectNode(const QString &id)
{
    const QModelIndex i = id.isEmpty() ? QModelIndex() : m_list->mapFromSource(m_model->indexOf(id));
    if (i.isValid())
        m_list->selectRow(i);
    else
        m_list->clearSelection();
}

void NetworkTab::goToNode(const QString &id)
{
    selectNode(id);
    m_list->setFocus(Qt::OtherFocusReason);
}

void NetworkTab::showNodeMenu(const QString &id, const QPoint &globalPos)
{
    selectNode(id);
    popup(id.isEmpty() ? QList<NetRow>() : selectedRows(), globalPos);
}

void NetworkTab::showMenu(const QModelIndex &viewIndex, const QPoint &globalPos)
{
    // [iss-3] the rows every entry acts on: the selection when the clicked row is part of it
    QList<NetRow> rows;
    if (viewIndex.isValid())
        rows = m_list->selectionModel()->isSelected(viewIndex.sibling(viewIndex.row(), 0)) ? selectedRows()
                                                                                        : QList<NetRow>{m_model->rowAt(m_list->mapToSource(viewIndex))};
    popup(rows, globalPos);
}

void NetworkTab::connectRows(const QList<NetRow> &rows, bool on)
{
    for (const NetRow &r : rows) {
        if (!r.hasServer || !rowCan(net(), on ? NetworkActions::ConnectRow : NetworkActions::DisconnectRow, r.server))
            continue;
        if (on) core()->network()->connectServer(net(), r.server.id);
        else core()->network()->disconnectServer(net(), r.server.id);
    }
}

void NetworkTab::popup(const QList<NetRow> &rows, const QPoint &globalPos)
{
    using A = NetworkActions;
    const int count = int(rows.size());
    auto keysOf = [&](A::Action a) {
        QStringList l;
        for (const NetRow &r : rows)
            if (r.hasServer && rowCan(net(), a, r.server)) l << r.id;
        return l;
    };
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("serverMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    auto forRows = [&](A::Action a, const QString &text, auto slot) {
        const QStringList keys = keysOf(a);
        QAction *act = menu->addAction(text, this, slot);
        act->setEnabled(!keys.isEmpty());
        selmenu::targets(act, keys);
        return act;
    };
    const bool words = m_can.can(A::SwitchWords);
    if (m_can.can(A::ConnectRow))
        forRows(A::ConnectRow, words ? tr("Switch On") : NetworksPage::tr("Connect"), [this, rows] { connectRows(rows, true); });
    if (m_can.can(A::DisconnectRow))
        forRows(A::DisconnectRow, words ? tr("Switch Off") : NetworksPage::tr("Disconnect"), [this, rows] { connectRows(rows, false); });
    menu->addSeparator();
    if (m_can.can(A::Add))
        selmenu::notRows(menu->addAction(NetworksPage::tr("Add"), this, &NetworkTab::addServer));
    if (m_can.can(A::Edit)) {
        QAction *ed = menu->addAction(NetworksPage::tr("Edit"), this, &NetworkTab::editServer);
        ed->setEnabled(!keysOf(A::Edit).isEmpty());
        selmenu::oneRow(ed, count);
    }
    if (m_can.can(A::Remove))
        forRows(A::Remove, NetworksPage::tr("Remove"), [this] { removeServer(); });
    menu->addSeparator();
    if (m_can.can(A::Messages)) {
        const QString id = count == 1 && rows.first().hasServer ? rows.first().id : QString();
        QAction *msgs = menu->addAction(NetworksPage::tr("View Server Messages"), this, [this, id] { m_page->viewServerMessages(net(), id); });
        if (count == 0) selmenu::notRows(msgs);   // beside the rows: everything the network's servers said
        else selmenu::oneRow(msgs, count);
        menu->addSeparator();
    }
    if (count > 0) {
        QStringList ids, addresses;
        for (const NetRow &r : rows) {
            const QString a = r.hasServer ? r.server.address : r.node.address;
            if (a.isEmpty()) continue;
            ids << r.id;
            addresses << a;
        }
        QAction *copy = menu->addAction(tr("Copy Address"), this, [addresses] { QGuiApplication::clipboard()->setText(addresses.join(QLatin1Char('\n'))); });
        copy->setEnabled(!ids.isEmpty() && !hideAddresses());
        selmenu::targets(copy, ids);
        m_view->extendMenu(menu, rows);
        menu->addSeparator();
    }
    QAction *hide = menu->addAction(tr("Hide Addresses"));
    hide->setCheckable(true);
    hide->setChecked(hideAddresses());
    hide->setToolTip(tr("Show no address and no ID on the Networks page, for a picture you want to show others"));
    connect(hide, &QAction::triggered, m_page, &NetworksPage::setAddressesHidden);
    selmenu::notRows(hide);
    selmenu::notRows(menu->addAction(NetworksPage::tr("Select All"), m_list, &QTreeView::selectAll));
    tips::explainMenu(menu);   // [ui-g] tool tips + status bar text of the entries
    menu->popup(globalPos);
}

// --------------------------------------------------------------------------------- add, edit, remove

void NetworkTab::addServer()
{
    ServerDialog dlg(net() == Net::ED2K ? NetworksPage::tr("Add Server") : tr("Add to %1").arg(networkTabTitle(net())), this);
    dlg.setKind(m_can.defaultPort, m_can.can(NetworkActions::AddByLink));
    const bool byLink = m_can.can(NetworkActions::AddByLink);
    while (dlg.exec() == QDialog::Accepted && !dlg.address().isEmpty()) {
        if (byLink && !isEd3kNodeLink(dlg.address())) {   // the window comes back with what was typed
            QMessageBox::warning(this, NetworksPage::tr("OctoMX"),
                                 MainWindow::tr("Not an ed3k node link OctoMX can use: %1").arg(oneLine(dlg.address()).left(100)));
            continue;
        }
        core()->network()->addServer(net(), dlg.address(), dlg.name());
        return;
    }
}

void NetworkTab::editServer()
{
    const QList<NetRow> rows = selectedRows();
    if (rows.size() != 1 || !rows.first().hasServer || !rowCan(net(), NetworkActions::Edit, rows.first().server))
        return;
    const ServerEntry e = rows.first().server;
    ServerDialog dlg(NetworksPage::tr("Edit Server"), this);
    dlg.setKind(m_can.defaultPort, false);
    dlg.setAddress(e.address);
    dlg.setName(e.name);
    if (dlg.exec() == QDialog::Accepted && !dlg.address().isEmpty()
        && !core()->network()->editServer(net(), e.id, dlg.address(), dlg.name()))
        QMessageBox::warning(this, NetworksPage::tr("OctoMX"), NetworksPage::tr("The server %1 is no longer in the list.").arg(e.address));
}

void NetworkTab::removeServer()
{
    QList<ServerEntry> victims;
    for (const NetRow &r : selectedRows())
        if (r.hasServer && rowCan(net(), NetworkActions::Remove, r.server))
            victims << r.server;
    if (victims.isEmpty())
        return;
    if (QMessageBox::question(this, NetworksPage::tr("OctoMX"),
                              victims.size() == 1 ? NetworksPage::tr("Remove the server %1?").arg(victims.first().name.isEmpty() ? victims.first().address : victims.first().name)
                                                  : NetworksPage::tr("Remove these %n servers?", nullptr, int(victims.size())),
                              QMessageBox::Ok | QMessageBox::Cancel) != QMessageBox::Ok)
        return;
    for (const ServerEntry &e : std::as_const(victims))
        core()->network()->removeServer(net(), e.id);
}

} // namespace mx::ui

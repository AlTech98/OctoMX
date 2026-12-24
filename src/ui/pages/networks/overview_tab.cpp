// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/pages/networks/overview_tab.h"

#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMenu>
#include <QtWidgets/QRadioButton>

#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/connection_test.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/kit/core_text.h"
#include "ui/kit/fit_need.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/theme.h"
#include "ui/kit/tips.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/models/network_list_model.h"
#include "ui/pages/networks/network_actions.h"
#include "ui/pages/networks_page.h"

namespace mx::ui {

// Most texts were on the page itself before 6.14: NetworksPage::tr() keeps their translations.
OverviewTab::OverviewTab(NetworksPage *page, QWidget *parent) : QWidget(parent), m_page(page)
{
    setObjectName(QStringLiteral("networksOverview"));
    m_lamp = new StatusIndicator(this);
    m_headline = new QLabel(this);
    m_headline->setObjectName(QStringLiteral("statusHeadline"));
    m_headline->setFont(largeFont());   // the headline is ~10 pt bold in the original WinMX
    connect(Fonts::instance(), &Fonts::changed, m_headline, [this] { m_headline->setFont(largeFont()); });
    m_detail = new StaticText(QString(), this);
    m_detail->setObjectName(QStringLiteral("statusDetail"));
    m_i2p = new StaticText(QString(), this);
    m_i2p->setObjectName(QStringLiteral("statusI2p"));
    m_i2p->setToolTip(NetworksPage::tr("I2P hides your address from the other users of a torrent or of the OctoMX network, if you switch it on in Settings > I2P"));

    m_connect = new PushButton(NetworksPage::tr("Connect"), this);
    m_connect->setObjectName(QStringLiteral("btnConnect"));
    m_connect->setToolTip(NetworksPage::tr("Connect to every network that is switched on in Settings (OctoMX, BitTorrent, eD2k, Kad, Gnutella, Soulseek, web indexes)"));
    connect(m_connect, &QPushButton::clicked, this, [this] { core()->network()->connectAll(); });
    m_disconnect = new PushButton(NetworksPage::tr("Disconnect"), this);
    m_disconnect->setObjectName(QStringLiteral("btnDisconnect"));
    m_disconnect->setToolTip(NetworksPage::tr("Close the connections to all networks; transfers stop until you connect again"));
    connect(m_disconnect, &QPushButton::clicked, this, [this] { core()->network()->disconnectAll(); });
    m_connTest = new PushButton(NetworksPage::tr("Connection Test..."), this);   // [diag-1] UI_SPEC 8.11
    m_connTest->setObjectName(QStringLiteral("btnConnectionTest"));
    m_connTest->setToolTip(NetworksPage::tr("Check the ports, the router, port forwarding and why a download is slow"));
    connect(m_connTest, &QPushButton::clicked, this, [this] { ConnectionTestDialog::open(core(), m_page); });

    m_nameLabel = new StaticText(NetworksPage::tr("Screen Name:"), this);
    m_name = new StaticText(core()->network()->screenName(), this);
    m_name->setObjectName(QStringLiteral("screenName"));
    connect(core()->network(), &NetworkService::screenNameChanged, this, [this](const QString &n) { m_name->setText(n); });
    m_change = new PushButton(NetworksPage::tr("Change"), this);
    m_change->setObjectName(QStringLiteral("btnChangeName"));
    m_change->setToolTip(NetworksPage::tr("Choose another screen name: the name other users see in chat, the Hotlist and transfers"));
    connect(m_change, &QPushButton::clicked, this, &OverviewTab::changeScreenName);

    m_typeLabel = new StaticText(NetworksPage::tr("Connection Type"), this);
    m_primary = new QRadioButton(NetworksPage::tr("Make a primary connection to the network"), this);
    m_primary->setObjectName(QStringLiteral("radioPrimary"));
    m_secondary = new QRadioButton(NetworksPage::tr("Make a secondary connection to the network"), this);
    m_secondary->setObjectName(QStringLiteral("radioSecondary"));
    // [set-1] what the choice really changes: the OctoMX Peer Network has no primary / secondary roles, every user
    // connects alike; passing connections on for others is "Act as a relay" (Settings)
    m_secondary->setToolTip(NetworksPage::tr(
        "On the OctoMX Peer Network every user connects the same way.  This choice only changes what OctoMX shows: "
        "the time online instead of the connection counts, and no Host button for chat rooms."));
    m_primary->setToolTip(NetworksPage::tr(
        "The status line counts your connections and searches per minute, and you can host chat rooms.  Passing "
        "connections on for users who cannot accept incoming ones is set in Settings > Peer Network Options "
        "(\"Act as a relay for other users\"); limits for your line are on the Bandwidth Throttle page."));
    (core()->settings()->b(keys::identity::PrimaryConnection) ? m_primary : m_secondary)->setChecked(true);
    connect(m_primary, &QRadioButton::toggled, this, [this](bool on) { core()->settings()->setValue(keys::identity::PrimaryConnection, on); });
    connect(core()->settings(), &Settings::changed, this, [this](const QString &key, const QVariant &v) {
        if (key == keys::identity::PrimaryConnection)
            (v.toBool() ? m_primary : m_secondary)->setChecked(true);
    });

    m_list = new MxListView(this);
    m_list->setObjectName(QStringLiteral("networkList"));
    m_list->setSortingEnabled(false);
    m_list->setRowHeight(16);
    m_model = new NetworkListModel(core()->network(), this);
    m_list->setModel(m_model);
    m_list->setDefaultColumnWidths({130, 380, 200});
    m_list->setFillColumns({NetworkListModel::State});
    m_list->setStateKey(core()->settings(), QStringLiteral("networks"));
    connect(m_list, &MxListView::contextMenuAt, this, &OverviewTab::showMenu);
    connect(m_list, &MxListView::rowActivated, this, [this](const QModelIndex &vi) {
        emit openNetwork(m_model->netAt(m_list->mapToSource(vi)));
    });
    // the box in front of a network's name
    connect(m_list, &QAbstractItemView::clicked, this, [this](const QModelIndex &vi) {
        const QModelIndex i = m_list->mapToSource(vi);
        if (i.column() != NetworkListModel::Network)
            return;
        const int x = m_list->viewport()->mapFromGlobal(QCursor::pos()).x() - m_list->visualRect(vi).left();
        if (x < 0 || x > S(20))
            return;
        const Net n = m_model->netAt(i);
        core()->network()->setEnabled(n, !core()->network()->isEnabled(n));
    });
}

mx::Core *OverviewTab::core() const { return m_page->core(); }

void OverviewTab::refreshStatus()
{
    NetworkService *net = core()->network();
    const ConnState s = net->overallState();
    m_lamp->setState(s == ConnState::Connected ? 2 : s == ConnState::Connecting ? 1 : 0);
    m_headline->setText(coreText(net->overallHeadline()));   // [lang-1] the core's English texts
    m_connect->setEnabled(s != ConnState::Connected && s != ConnState::Connecting);
    m_disconnect->setEnabled(s == ConnState::Connected || s == ConnState::Connecting);
}

void OverviewTab::setI2pText(const QString &text) { m_i2p->setText(text); }

void OverviewTab::setReachNotes(const QList<ReachNote> &notes)
{
    m_model->setReachNotes(notes);
    m_detail->setText(coreTextLines(core()->network()->overallDetail()));   // the words below go when the ports are open
    m_detail->setToolTip(QString());
    if (core()->network()->overallState() != ConnState::Connected || notes.isEmpty())
        return;
    // [fw-ui] "Ready": searching and downloading work; that others can hardly reach you is said too, the networks
    // in the tool tip (the same words as the Connection Test's summary)
    QStringList what;
    for (const ReachNote &n : notes) what << coreText(n.clause);
    //: Networks page, OctoMX Peer Network, Connection Status, under "Ready" (one line, about 60 characters): connected, but a port is closed on some network
    m_detail->setText(NetworksPage::tr("You can search and download now; others can hardly reach you."));
    //: the tool tip of that line. %1: what others can still get on each network whose port is closed ("eD2k only through the server, not to LowID users, Kad not at all (no buddy yet)")
    m_detail->setToolTip(NetworksPage::tr("Others can hardly get your shared files: %1.\nSearching and downloading work. Forward the ports in your "
                            "router, or let OctoMX map them (Settings, Internet Connection, Incoming TCP Connections); the "
                            "Connection Test names the ports.").arg(what.join(QStringLiteral(", "))));
}

void OverviewTab::saveState() { m_list->saveState(); }

void OverviewTab::resizeEvent(QResizeEvent *)
{
    // left: the state and its buttons; right: who you are. Both halves have the same height
    const int half = qMax(S(380), width() / 2);
    const int rx = half + S(8), rw = width() - rx - S(6);
    m_lamp->move(SP(10, 10));
    m_headline->setGeometry(S(54), S(10), half - S(58), S(16));
    m_detail->setGeometry(S(54), S(31), half - S(58), S(14));
    m_i2p->setGeometry(S(54), S(49), half - S(58), S(14));
    int x = S(10);
    for (PushButton *b : {m_connect, m_disconnect, m_connTest}) {
        const int w = qMax(S(b == m_connTest ? 126 : 100), buttonNeed(b));
        b->setGeometry(x, S(76), w, S(22));
        x += w + S(6);
    }
    const int lw = m_nameLabel->fontMetrics().horizontalAdvance(m_nameLabel->text()) + S(6);
    const int cw = qMax(S(76), buttonNeed(m_change));
    m_nameLabel->setGeometry(rx, S(12), lw, S(14));
    m_change->setGeometry(rx + rw - cw, S(8), cw, S(22));
    m_name->setGeometry(rx + lw, S(12), qMax(0, rw - lw - cw - S(6)), S(14));
    m_typeLabel->setGeometry(rx, S(38), rw, S(14));
    m_primary->setGeometry(rx, S(56), rw, S(16));
    m_secondary->setGeometry(rx, S(76), rw, S(16));
    m_list->setGeometry(0, S(106), width(), qMax(0, height() - S(106)));
}

void OverviewTab::changeScreenName()
{
    ChangeNameDialog dlg(core()->network()->screenName(), m_page);
    if (dlg.exec() == QDialog::Accepted && !dlg.name().isEmpty())
        core()->network()->setScreenName(dlg.name());
}

QList<Net> OverviewTab::selectedNets() const
{
    QList<Net> l;
    for (const QModelIndex &i : m_list->selectedSourceRows())
        l << m_model->netAt(i);
    return l;
}

void OverviewTab::showMenu(const QModelIndex &viewIndex, const QPoint &globalPos)
{
    NetworkService *net = core()->network();
    // [iss-3] the rows every entry acts on: the selection when the clicked row is part of it
    QList<Net> nets;
    if (viewIndex.isValid())
        nets = m_list->selectionModel()->isSelected(viewIndex.sibling(viewIndex.row(), 0)) ? selectedNets()
                                                                                        : QList<Net>{m_model->netAt(m_list->mapToSource(viewIndex))};
    const int count = int(nets.size());
    QStringList keys;
    bool allEnabled = count > 0;
    for (Net n : std::as_const(nets)) {
        keys << netName(n);
        allEnabled = allEnabled && net->isEnabled(n);
    }
    const Net first = nets.value(0, Net::Unknown);
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("networkMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QAction *open = menu->addAction(tr("Open Tab"), this, [this, first] { emit openNetwork(first); });
    open->setToolTip(tr("Show everything about this network: its state, its servers or users and its map"));
    open->setEnabled(m_page->hasTab(first));
    selmenu::oneRow(open, count);
    menu->addSeparator();
    QAction *c = menu->addAction(NetworksPage::tr("Connect"), this, [net, nets] { for (Net n : nets) net->connectNetwork(n); });
    QAction *d = menu->addAction(NetworksPage::tr("Disconnect"), this, [net, nets] { for (Net n : nets) net->disconnectNetwork(n); });
    // [iss-3] checked = every selected network is on; a click sets it for all of them
    QAction *en = menu->addAction(NetworksPage::tr("Enabled"));
    en->setCheckable(true);
    en->setChecked(allEnabled);
    connect(en, &QAction::triggered, this, [net, nets, allEnabled] { for (Net n : nets) net->setEnabled(n, !allEnabled); });
    for (QAction *a : {c, d, en}) {
        a->setEnabled(count > 0);
        selmenu::targets(a, keys);
    }
    menu->addSeparator();
    QAction *st = menu->addAction(tr("Settings..."), this, [this, first] {
        for (const NetworkTabInfo &t : networkTabs())
            if (t.net == first) m_page->mainWindow()->openSettings(QString::fromLatin1(t.settingsPage));
    });
    st->setToolTip(tr("Open the settings of this network"));
    st->setEnabled(count > 0);
    selmenu::oneRow(st, count);
    menu->addSeparator();
    selmenu::notRows(menu->addAction(NetworksPage::tr("Select All"), m_list, &QTreeView::selectAll));
    tips::explainMenu(menu);   // [ui-g] tool tips + status bar text of the entries
    menu->popup(globalPos);
}

} // namespace mx::ui

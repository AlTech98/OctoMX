// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/core_text.h"
#include "ui/pages/networks_page.h"

#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QTextStream>
#include <QtCore/QTimer>
#include <QtGui/QPainter>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QInputDialog>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QStackedWidget>

#include "mx/i2p.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/server_messages.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/models/server_model.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks/overview_tab.h"

namespace mx::ui {

// ------------------------------------------------------------------------------ StatusIndicator

StatusIndicator::StatusIndicator(QWidget *parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("statusIndicator"));
    setFixedSize(SS(32, 56));
    connect(Colors::instance(), &Colors::changed, this, qOverload<>(&QWidget::update));
}

void StatusIndicator::setState(int s)
{
    if (m_state == s)
        return;
    m_state = s;
    update();
}

void StatusIndicator::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), color(keys::colors::StatusLedOff));
    // lamp 24×13, inset 4 px from the sides; traffic-light positions (green at the bottom)
    const int lampH = S(13);
    int y = height() - S(4) - lampH;                     // green
    QColor c = color(keys::colors::StatusLedOn);
    if (m_state == 1) {
        y = (height() - lampH) / 2;
        c = color(ckeys::StatusLedConnecting);
    } else if (m_state == 0) {
        y = S(4);
        c = color(ckeys::StatusLedError);
    }
    const QRect lamp(S(4), y, width() - S(8), lampH);
    p.fillRect(lamp, c);
    draw::edge(&p, lamp, c.darker(200), c.darker(200));
}

// --------------------------------------------------------------------------------- NetworksPage

NetworksPage::NetworksPage(mx::Core *core, MainWindow *mw, QWidget *parent)
    : Page(QStringLiteral("networks"), tr("Networks"), core, mw, parent)
{
    setHideAddresses(core->settings()->value(QStringLiteral("ui/networkMapHideAddresses")).toBool());
    m_strip = new TabStrip(this);
    m_strip->setObjectName(QStringLiteral("networksTabs"));
    m_strip->setStretch(true);
    m_strip->setTwoRows(true);
    m_stack = new QStackedWidget(this);
    m_overview = new OverviewTab(this, m_stack);
    m_stack->addWidget(m_overview);
    //: Networks page: the first tab, before one tab for each network
    m_strip->addTab(tr("Overview"));
    m_strip->tabButton(0)->setObjectName(QStringLiteral("subtab_overview"));
    m_strip->tabButton(0)->setToolTip(tr("The state of all networks, your screen name and the connection type"));
    for (const NetworkTabInfo &info : networkTabs()) {
        if (!networkTabReady(info.net))
            continue;
        auto *tab = new NetworkTab(this, info, m_stack);
        m_tabs << tab;
        m_stack->addWidget(tab);
        m_strip->tabButton(m_strip->addTab(networkTabTitle(info.net)))->setObjectName(QStringLiteral("subtab_") + tab->key());
    }
    // the tab persists by name (ui/networksTab); the number of 6.13 and before (ui/networksSubTab) stays as it is
    const int at = indexOf(core->settings()->value(QStringLiteral("ui/networksTab")).toString());
    m_strip->setCurrentIndex(qMax(0, at));
    m_stack->setCurrentIndex(qMax(0, at));
    connect(m_strip, &TabStrip::currentChanged, this, [this](int i) {
        m_stack->setCurrentIndex(i);
        this->core()->settings()->setValue(QStringLiteral("ui/networksTab"), currentTab());
        showCurrent();
        emit statusChanged();
    });
    connect(m_overview, &OverviewTab::openNetwork, this, [this](Net n) {
        for (int i = 0; i < m_tabs.size(); ++i)
            if (m_tabs.at(i)->net() == n) m_strip->setCurrentIndex(i + 1);
    });

    NetworkService *net = core->network();
    connect(net, &NetworkService::overallChanged, this, &NetworksPage::refreshStatus);
    connect(net, &NetworkService::networkChanged, this, &NetworksPage::refreshStatus);
    connect(net, &NetworkService::summaryChanged, this, &NetworksPage::statusChanged);
    // [fw-ui] whether others can reach each network: asked at most once a second, also when the Connection Test learns more
    m_reachTimer = new QTimer(this);
    m_reachTimer->setSingleShot(true);
    m_reachTimer->setInterval(1000);
    connect(m_reachTimer, &QTimer::timeout, this, [this] {
        if (m_reachDirty) refreshReach();
    });
    if (core->diagnostics())
        connect(core->diagnostics(), &DiagnosticsService::reportChanged, this, &NetworksPage::refreshReach);
    connect(core->settings(), &Settings::changed, this, [this](const QString &key, const QVariant &) {
        if (key == keys::identity::PrimaryConnection) emit statusChanged();
    });
    connect(Colors::instance(), &Colors::changed, this, &NetworksPage::refreshStatus);
    refreshStatus();
}

int NetworksPage::indexOf(const QString &tab) const
{
    if (tab == QLatin1String("overview"))
        return 0;
    for (int i = 0; i < m_tabs.size(); ++i)
        if (m_tabs.at(i)->key() == tab) return i + 1;
    return -1;
}

QString NetworksPage::currentTab() const
{
    const int i = m_strip->currentIndex();
    return i <= 0 ? QStringLiteral("overview") : m_tabs.at(i - 1)->key();
}

NetworkTab *NetworksPage::tab(Net n) const
{
    for (NetworkTab *t : m_tabs)
        if (t->net() == n) return t;
    return nullptr;
}

MxListView *NetworksPage::networkList() const { return m_overview->list(); }

MxListView *NetworksPage::serverList(Net n) const
{
    const NetworkTab *t = tab(n);
    return t ? t->list() : nullptr;
}

// only the tab on the screen fills its list and has its map read; of a hidden or minimised window none does
void NetworksPage::showCurrent()
{
    const int cur = m_onScreen ? m_strip->currentIndex() - 1 : -1;
    for (int i = 0; i < m_tabs.size(); ++i)
        if (i != cur) m_tabs.at(i)->setShown(false);
    if (cur >= 0) m_tabs.at(cur)->setShown(true);
}

void NetworksPage::showEvent(QShowEvent *e)
{
    Page::showEvent(e);
    m_onScreen = true;
    if (m_statusStale)
        refreshStatus();
    showCurrent();
}

void NetworksPage::hideEvent(QHideEvent *e)
{
    Page::hideEvent(e);
    m_onScreen = false;
    showCurrent();
}

void NetworksPage::refreshI2p()
{
    I2p *i2p = core()->network()->i2p();   // the core makes it when it starts
    if (i2p)
        connect(i2p, &I2p::changed, this, &NetworksPage::refreshI2p, Qt::UniqueConnection);
    if (!isVisible()) {   // [iss-7] hidden: once when it is shown again
        m_statusStale = true;
        return;
    }
    m_overview->setI2pText(tr("I2P: %1").arg(i2p ? coreText(i2p->status().text) : tr("Off")));   // [lang-1] review 3: through coreText
    if (NetworkTab *t = tab(Net::Unknown)) t->refreshState();
}

void NetworksPage::resizeEvent(QResizeEvent *)
{
    const int w = width() - S(4), h = m_strip->heightFor(w);
    m_strip->setFixedHeight(h);
    m_strip->setGeometry(S(2), S(5), w, h);
    const int top = S(5) + h;
    m_stack->setGeometry(0, top, width(), qMax(0, height() - top));
}

void NetworksPage::saveState()
{
    m_overview->saveState();
    for (NetworkTab *t : std::as_const(m_tabs)) t->saveState();
    core()->settings()->setValue(QStringLiteral("ui/networksTab"), currentTab());
}

void NetworksPage::setAddressesHidden(bool on)
{
    core()->settings()->setValue(QStringLiteral("ui/networkMapHideAddresses"), on);
    setHideAddresses(on);
    for (NetworkTab *t : std::as_const(m_tabs)) t->redraw();
    applyReach();                            // the states and their tool tips, which can name a server
    m_overview->list()->viewport()->update();
}

void NetworksPage::refreshStatus()
{
    // [iss-7] every status report of every network came here, also while another page is shown (the
    // status bar of a hidden page is not shown, the lamp and texts are not seen): only a mark now,
    // the refresh runs once when the page is shown again (showEvent)
    if (!isVisible()) {
        m_statusStale = true;
        return;
    }
    m_statusStale = false;
    ++m_statusRefreshes;
    refreshI2p();
    m_overview->refreshStatus();
    refreshReach();   // [fw-ui] the detail, when a network is closed to others
    applyReach();     // [maps-1] also while the timer runs: refreshStatus() wrote the plain detail
    emit statusChanged();
}

void NetworksPage::refreshReach()
{
    if (!isVisible()) {   // [iss-7] as the status: once when the page is shown again
        m_statusStale = true;
        return;
    }
    if (m_reachTimer->isActive()) {
        m_reachDirty = true;
        return;
    }
    m_reachDirty = false;
    m_reachTimer->start();
    DiagnosticsService *d = core()->diagnostics();
    m_reachNotes = d ? d->reachNotes() : QList<ReachNote>();
    applyReach();
}

void NetworksPage::applyReach()
{
    m_overview->setReachNotes(m_reachNotes);
    for (int i = 0; i < m_tabs.size(); ++i) {
        NetworkTab *t = m_tabs.at(i);
        ReachNote note;
        for (const ReachNote &n : std::as_const(m_reachNotes))
            if (n.net == t->net()) note = n;
        t->setReachNote(note);
        ThinButton *b = m_strip->tabButton(i + 1);
        b->setSquare(t->stateColor());
        //: Networks page, the tool tip of a network's tab. %1: "Kad", %2: its state ("Connected: 40 contacts")
        b->setToolTip(tr("%1: %2").arg(networkTabTitle(t->net()), t->stateText()));
    }
}

QStringList NetworksPage::statusFields() const
{
    NetworkService *net = core()->network();
    const ConnState s = net->overallState();
    if (s == ConnState::Connecting)
        return {tr("Connecting...")};
    if (s != ConnState::Connected)
        return {tr("Offline")};
    if (!core()->settings()->b(keys::identity::PrimaryConnection))
        return {tr("Online")};
    // primary: Online · <P> Primary Connections · <S> Incoming Secondary Connections · <n> / <n> SPPM
    const NetworkSummary sum = net->summary();
    return {tr("Online"), tr("%n Primary Connection(s)", nullptr, sum.primary),
            // the original's label; what it counts here (peers of transfers) is in its tool tip, statusFieldTips()
            tr("%n Incoming Secondary Connection(s)", nullptr, sum.secondary),   // [ui-e] engine-4: NetworkSummary::secondary
            tr("%1 / %2 SPPM").arg(sum.searchesPerMinute).arg(sum.searchesPerMinute)};
}

QStringList NetworksPage::statusFieldTips() const
{
    // [fw-ui] the field of the peers of transfers (the third one of the primary status line)
    if (statusFields().size() < 4)
        return {};
    return {QString(), QString(),
            //: the tool tip of the status bar field "%n Incoming Secondary Connections"
            tr("Peers you exchange file data with now: sources of your downloads (connected or waiting in their queue) and "
               "users downloading from you. Most of them are connections OctoMX opened, so the number does not show that "
               "others can reach you."),
            QString()};
}

bool NetworksPage::selectSubTab(const QString &name)
{
    const QString n = name.toLower();
    // the two tabs of 6.13 and before, in old scripts
    for (const char *old : {"wpn", "winmx", "other", "opennap", "0", "1"})
        if (n == QLatin1String(old)) {
            m_strip->setCurrentIndex(0);
            return true;
        }
    const int i = indexOf(n);
    if (i >= 0)
        m_strip->setCurrentIndex(i);
    return i >= 0;
}

void NetworksPage::findList()
{
    // "Find .MET": the URL the eD2k plugin downloads its server list from
    Settings *s = core()->settings();
    bool ok = false;
    const QString url = QInputDialog::getText(this, tr("Find .MET"), tr("Download the eD2k server list from this address:"),
                                              QLineEdit::Normal, s->s(keys::ed2k::ServerListUrl), &ok);
    if (ok)
        s->setValue(keys::ed2k::ServerListUrl, url.trimmed());
}

void NetworksPage::importList()
{
    const QString path = s_importHook ? s_importHook(this)
                                      : QFileDialog::getOpenFileName(this, tr("Import .MET"), QString(),
                                                                     tr("Server and node lists (*.met *.met.gz *.txt *.dat *.ed3knod);;All files (*)"));
    if (path.isEmpty())
        return;
    // binary eD2k server.met (also gzip'ed), "host:port name" text lists and ed2k://|server| links
    // [ed3k-1] an ed3k node list (.ed3knod) says what it is in its first bytes
    QFile head(path);
    const bool ed3kNodes = head.open(QIODevice::ReadOnly) && head.read(7) == "ed3knod";
    head.close();
    const int n = core()->network()->importServerList(ed3kNodes ? Net::Ed3k : Net::ED2K, path);
    const QString msg = ed3kNodes ? (n < 0 ? tr("%1 is not an ed3k node list OctoMX can use.").arg(QFileInfo(path).fileName())
                                           : tr("%n ed3k node(s) imported.", nullptr, n))   // [ed3k-12]
                      : n < 0 ? tr("%1 is not a server list OctoMX can read.").arg(QFileInfo(path).fileName())
                              : tr("%n server(s) imported.", nullptr, n);   // [qa-2] no "(s)"
    if (s_importHook)
        m_lastImportMessage = msg;
    else
        QMessageBox::information(this, tr("Import .MET"), msg);
}

std::function<QString(QWidget *)> NetworksPage::s_importHook;

void NetworksPage::viewServerMessages(Net n, const QString &serverId)
{
    const QString key = netName(n) + QLatin1Char('|') + serverId;
    if (ServerMessagesWindow *w = m_msgWindows.value(key)) {
        w->show();
        w->raise();
        w->activateWindow();
        return;
    }
    auto *w = new ServerMessagesWindow(core(), n, serverId, mainWindow());
    m_msgWindows.insert(key, w);
    connect(w, &QObject::destroyed, this, [this, key] { m_msgWindows.remove(key); });
    w->show();
}

void NetworksPage::exportList()
{
    const QString path = QFileDialog::getSaveFileName(this, tr("Export .MET"), QStringLiteral("servers.txt"),
                                                      tr("Text server list (*.txt)"));
    if (path.isEmpty())
        return;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    QTextStream ts(&f);
    for (const ServerEntry &e : core()->network()->servers(Net::ED2K))
        ts << e.address << ' ' << e.name << '\n';
}

} // namespace mx::ui

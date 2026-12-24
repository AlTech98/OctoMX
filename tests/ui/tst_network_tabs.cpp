// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The Networks page: Overview and one tab per network (docs/designs/network-maps/tabs.md). The tabs and their
// order, the buttons each network has, that no row of servers() is lost, the setting of the tab, the strip in a narrow
// window, the switch, hidden addresses, and what a tab reads while it is not on the screen.
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QRadioButton>

#include "uib_helpers.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/widgets.h"
#include "ui/models/network_list_model.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks/overview_tab.h"
#include "ui/pages/networks_page.h"

using namespace mx;
using namespace mx::ui;

class TstNetworkTabs : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkService *net() const { return m_app.core->network(); }

private slots:
    void initTestCase()
    {
        m_app.start(m_dir.path());
        m_app.mw->showPage(QStringLiteral("networks"));
    }

    void theTabs()
    {
        auto *strip = page()->findChild<TabStrip *>(QStringLiteral("networksTabs"));
        QStringList names, want{QStringLiteral("Overview")};
        for (int i = 0; i < strip->count(); ++i) names << strip->tabText(i);
        for (const NetworkTabInfo &t : networkTabs())
            if (networkTabReady(t.net)) want << networkTabTitle(t.net);
        QCOMPARE(names, want);
        QVERIFY(names.startsWith(QStringLiteral("Overview")));
        QCOMPARE(names.mid(1, 9), (QStringList{QStringLiteral("OctoMX"), QStringLiteral("BitTorrent"), QStringLiteral("eD2k"), QStringLiteral("Kad"),
                                              QStringLiteral("Gnutella"), QStringLiteral("Soulseek"), QStringLiteral("ed3k"), QStringLiteral("Rats"),
                                              QStringLiteral("Web")}));
        for (int i = 0; i < strip->count(); ++i) {
            QVERIFY(!strip->tabButton(i)->toolTip().isEmpty());
            QCOMPARE(strip->tabButton(i)->square().isValid(), i > 0);   // Overview is no network
        }
        // names: the two tabs of 6.13 open Overview, a wrong one changes nothing
        QVERIFY(page()->selectSubTab(QStringLiteral("kad")));
        QVERIFY(!page()->selectSubTab(QStringLiteral("nonsense")));
        QCOMPARE(page()->currentTab(), QStringLiteral("kad"));
        for (const char *old : {"wpn", "winmx", "other", "opennap", "0", "1"}) {
            page()->selectSubTab(QStringLiteral("kad"));
            QVERIFY(page()->selectSubTab(QString::fromLatin1(old)));
            QCOMPARE(page()->currentTab(), QStringLiteral("overview"));
        }
    }

    // the table "What each network can do" of the design
    void whatEachNetworkCanDo_data()
    {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QStringList>("buttons");
        const QString c = QStringLiteral("btnSrvConnect"), d = QStringLiteral("btnSrvDisconnect"), a = QStringLiteral("btnSrvAdd"),
                      e = QStringLiteral("btnSrvEdit"), r = QStringLiteral("btnSrvRemove");
        QTest::newRow("OctoMX") << "octomx" << QStringList{c, d, a, e, r};
        QTest::newRow("BitTorrent") << "bittorrent" << QStringList{c, a, e, r};
        QTest::newRow("eD2k") << "ed2k" << QStringList{c, d, a, e, r, QStringLiteral("btnFindMet"), QStringLiteral("btnImportMet"), QStringLiteral("btnExportMet")};
        QTest::newRow("Kad") << "kad" << QStringList{c, a, e, r};
        QTest::newRow("Gnutella") << "gnutella" << QStringList{c, d, a, e, r};
        QTest::newRow("Soulseek") << "soulseek" << QStringList{c, d};
        QTest::newRow("ed3k") << "ed3k" << QStringList{a, r, QStringLiteral("btnImportNodes")};
        QTest::newRow("Rats") << "rats" << QStringList{d};
        QTest::newRow("Web") << "web" << QStringList{c, d, r};
    }
    void whatEachNetworkCanDo()
    {
        QFETCH(QString, key);
        QFETCH(QStringList, buttons);
        QVERIFY(page()->selectSubTab(key));
        QStringList have;
        for (NetworkTab *t : page()->findChildren<NetworkTab *>()) {
            if (t->key() != key) continue;
            for (QPushButton *b : t->findChildren<QPushButton *>(QString(), Qt::FindDirectChildrenOnly)) {
                const QString n = b->objectName().section(QLatin1Char('_'), 0, 0);
                if (n.startsWith(QLatin1String("btnSrv")) || n.endsWith(QLatin1String("Met")) || n == QLatin1String("btnImportNodes")) have << n;
                QVERIFY2(!b->toolTip().isEmpty(), qPrintable(b->objectName()));
                if (!b->isHidden()) QVERIFY2(t->rect().contains(b->geometry()), qPrintable(b->objectName()));
            }
            for (const char *n : {"btnNetConnect", "btnNetDisconnect", "btnNetSettings", "chkEnabled"})
                QVERIFY2(t->findChild<QWidget *>(QLatin1String(n) + QLatin1Char('_') + key), n);
        }
        have.sort();
        buttons.sort();
        QCOMPARE(have, buttons);
    }

    void noRowIsLost()
    {
        for (NetworkTab *t : page()->findChildren<NetworkTab *>()) {
            if (t->net() == Net::Unknown) continue;
            page()->selectSubTab(t->key());
            for (const ServerEntry &e : net()->servers(t->net())) QVERIFY2(t->model()->indexOf(e.id).isValid(), qPrintable(e.id));
        }
        // a network that is added is a row of Overview without anybody thinking of it
        const NetworkListModel *m = page()->overview()->model();
        for (const NetworkStatus &s : net()->networks()) QVERIFY2(m->indexOf(s.net).isValid(), qPrintable(netName(s.net)));
    }

    void onlyTheTabOnTheScreenIsFilled()
    {
        page()->selectSubTab(QStringLiteral("overview"));
        NetworkTab *gn = page()->tab(Net::Gnutella);
        const int rows = gn->model()->rowCount();
        net()->addServer(Net::Gnutella, QStringLiteral("192.0.2.77:6346"));
        QCOMPARE(gn->model()->rowCount(), rows);
        page()->selectSubTab(QStringLiteral("gnutella"));
        QVERIFY(gn->model()->indexOf(QStringLiteral("192.0.2.77:6346")).isValid());
        net()->addServer(Net::Gnutella, QStringLiteral("192.0.2.78:6346"));   // shown: at once
        QVERIFY(gn->model()->indexOf(QStringLiteral("192.0.2.78:6346")).isValid());
        m_app.mw->showPage(QStringLiteral("search"));
        const int before = gn->model()->rowCount();
        net()->removeServer(Net::Gnutella, QStringLiteral("192.0.2.78:6346"));
        QCOMPARE(gn->model()->rowCount(), before);
        m_app.mw->showPage(QStringLiteral("networks"));
        QTRY_VERIFY(!gn->model()->indexOf(QStringLiteral("192.0.2.78:6346")).isValid());
    }

    void theSwitch()
    {
        page()->selectSubTab(QStringLiteral("gnutella"));
        NetworkTab *t = page()->tab(Net::Gnutella);
        auto *box = t->findChild<QCheckBox *>(QStringLiteral("chkEnabled_gnutella"));
        auto *con = t->findChild<QPushButton *>(QStringLiteral("btnNetConnect_gnutella"));
        auto *dis = t->findChild<QPushButton *>(QStringLiteral("btnNetDisconnect_gnutella"));
        QVERIFY(box->isChecked());
        QVERIFY(dis->isEnabled());          // connecting: Disconnect stops the attempts (the old button Stop Attempts)
        box->click();
        QVERIFY(!net()->isEnabled(Net::Gnutella));
        QTRY_COMPARE(t->stateText(), QStringLiteral("Disabled"));
        QVERIFY(con->isEnabled() && !dis->isEnabled());
        page()->selectSubTab(QStringLiteral("overview"));
        const NetworkListModel *m = page()->overview()->model();
        QCOMPARE(m->indexOf(Net::Gnutella).siblingAtColumn(NetworkListModel::State).data().toString(), QStringLiteral("Disabled"));
        net()->setEnabled(Net::Gnutella, true);
        net()->connectNetwork(Net::Gnutella);
        QTRY_VERIFY(m->indexOf(Net::Gnutella).siblingAtColumn(NetworkListModel::State).data().toString() != QStringLiteral("Disabled"));
    }

    void overviewOpensATab()
    {
        page()->selectSubTab(QStringLiteral("overview"));
        MxListView *l = page()->networkList();
        emit l->rowActivated(l->mapFromSource(page()->overview()->model()->indexOf(Net::Rats)));
        QCOMPARE(page()->currentTab(), QStringLiteral("rats"));
    }

    void connectionType()
    {
        page()->selectSubTab(QStringLiteral("overview"));
        auto *second = page()->findChild<QRadioButton *>(QStringLiteral("radioSecondary"));
        auto *first = page()->findChild<QRadioButton *>(QStringLiteral("radioPrimary"));
        second->click();
        QVERIFY(!m_app.core->settings()->b(keys::identity::PrimaryConnection));
        QCOMPARE(page()->statusFields(), QStringList{QStringLiteral("Online")});
        first->click();
        QVERIFY(m_app.core->settings()->b(keys::identity::PrimaryConnection));
    }

    void theWindowForAdding()
    {
        for (const NetworkTabInfo &t : networkTabs()) {
            const NetworkActions can = networkActions(t.net);
            if (!can.can(NetworkActions::Add)) continue;
            ServerDialog d(QStringLiteral("Add"));
            d.setKind(can.defaultPort, can.can(NetworkActions::AddByLink));
            auto *host = d.findChild<QLineEdit *>(QStringLiteral("serverHost"));
            host->setText(t.net == Net::Ed3k ? QStringLiteral("ed3k:node:abc") : QStringLiteral("192.0.2.9"));
            QCOMPARE(d.address(), t.net == Net::Ed3k ? host->text() : QStringLiteral("192.0.2.9:%1").arg(can.defaultPort));
            QCOMPARE(d.findChild<QLineEdit *>(QStringLiteral("serverPort"))->isHidden(), t.net == Net::Ed3k);
        }
    }

    void whichRowsCanDoWhat()
    {
        ServerEntry e;
        e.id = QStringLiteral("x");
        e.state = ConnState::Connected;
        QVERIFY(!rowCan(Net::Kad, NetworkActions::Remove, e));       // a contact met on the network
        QVERIFY(!rowCan(Net::Overlay, NetworkActions::ConnectRow, e));   // linked already
        QVERIFY(rowCan(Net::Overlay, NetworkActions::DisconnectRow, e));
        QVERIFY(!rowCan(Net::Web, NetworkActions::Remove, e));       // a built-in index
        QVERIFY(!rowCan(Net::Rats, NetworkActions::ConnectRow, e));
        e.isStatic = true;
        QVERIFY(rowCan(Net::Kad, NetworkActions::Remove, e));
        QVERIFY(rowCan(Net::Web, NetworkActions::Remove, e));
        QVERIFY(!rowCan(Net::Http, NetworkActions::Add, e));
    }

    void hiddenAddresses()
    {
        page()->selectSubTab(QStringLiteral("ed2k"));
        ServerModel *m = page()->tab(Net::ED2K)->model();
        const QModelIndex i = m->index(0, 0);
        const QString address = m->rowAt(i).server.address;
        page()->setAddressesHidden(true);
        for (int r = 0; r < m->rowCount(); ++r)
            QVERIFY(!m->index(r, 1).data().toString().contains(QLatin1Char(':')));
        // a server without a name is called by its address, in its row and in the state of its network
        NetRow r;
        r.hasServer = true;
        r.server.net = Net::ED2K;
        r.server.address = QStringLiteral("192.0.2.9:4661");
        for (const char *name : {"192.0.2.9:4661", "192.0.2.9"}) {
            r.server.name = QString::fromLatin1(name);
            QVERIFY2(!ServerModel::rowName(r).contains(QLatin1String("192.")), qPrintable(ServerModel::rowName(r)));
        }
        r.server.name = QStringLiteral("Client 2.7.10.2");   // a version is no address
        QCOMPARE(ServerModel::rowName(r), r.server.name);
        const QString state = QStringLiteral("Connected to %1 (HighID)");
        QVERIFY(!networkTextWithoutAddresses(net(), Net::ED2K, state.arg(address)).contains(address.section(QLatin1Char(':'), 0, 0)));
        page()->setAddressesHidden(false);
        QCOMPARE(m->index(0, 1).data().toString(), address);
        QCOMPARE(networkTextWithoutAddresses(net(), Net::ED2K, state.arg(address)), state.arg(address));
    }

    // a double click on a dot goes to its row and connects nothing
    void doubleClickOnTheMap()
    {
        m_app.mw->activateWindow();
        page()->selectSubTab(QStringLiteral("ed2k"));
        NetworkTab *t = page()->tab(Net::ED2K);
        t->list()->clearSelection();
        QSignalSpy changed(net(), &NetworkService::serversChanged);
        bool found = false;
        for (MapCanvas *c : t->findChildren<MapCanvas *>())
            for (const MapHit &h : c->hits()) {
                if (h.id.isEmpty() || !t->model()->indexOf(h.id).isValid()) continue;
                // the smallest thing under the mouse is the one meant, which can be another dot
                QTest::mouseDClick(c, Qt::LeftButton, {}, (h.area.center() + c->contentsRect().topLeft()).toPoint());
                found = true;
                break;
            }
        QVERIFY(found);
        QCOMPARE(t->list()->selectedSourceRows().size(), 1);
        QCOMPARE(m_app.mw->focusWidget(), static_cast<QWidget *>(t->list()));
        QVERIFY(changed.isEmpty());
    }

    // a wrong ed3k link: the user is told, and the window comes back with it
    void aWrongLinkIsSaid()
    {
        page()->selectSubTab(QStringLiteral("ed3k"));
        NetworkTab *t = page()->tab(Net::Ed3k);
        const qsizetype before = net()->servers(Net::Ed3k).size();
        const QString wrong = QStringLiteral("ed3k:node?id=12&ep=nowhere");
        int step = 0;
        QString said, again;
        QTimer clicks;
        connect(&clicks, &QTimer::timeout, this, [&] {
            QWidget *w = QApplication::activeModalWidget();
            if (auto *box = qobject_cast<QMessageBox *>(w)) {
                said = box->text();
                step = 2;
                box->accept();
            } else if (auto *d = qobject_cast<ServerDialog *>(w)) {
                auto *host = d->findChild<QLineEdit *>(QStringLiteral("serverHost"));
                if (step == 0) {
                    host->setText(wrong);
                    step = 1;
                    d->accept();
                } else if (step == 2) {
                    again = host->text();
                    step = 3;
                    d->reject();
                }
            }
        });
        clicks.start(20);
        t->findChild<QPushButton *>(QStringLiteral("btnSrvAdd_ed3k"))->click();
        clicks.stop();
        QCOMPARE(step, 3);
        QVERIFY2(said.contains(wrong), qPrintable(said));
        QCOMPARE(again, wrong);
        QCOMPARE(net()->servers(Net::Ed3k).size(), before);
    }

    void theTabIsKeptByName()
    {
        Settings *s = m_app.core->settings();
        page()->selectSubTab(QStringLiteral("soulseek"));
        QCOMPARE(s->value(QStringLiteral("ui/networksTab")).toString(), QStringLiteral("soulseek"));
        NetworksPage again(m_app.core, m_app.mw);
        QCOMPARE(again.currentTab(), QStringLiteral("soulseek"));
        s->setValue(QStringLiteral("ui/networksTab"), QStringLiteral("gone"));
        NetworksPage unknown(m_app.core, m_app.mw);
        QCOMPARE(unknown.currentTab(), QStringLiteral("overview"));
        // the setting of 6.13 is neither read nor written
        s->setValue(QStringLiteral("ui/networksTab"), QString());
        s->setValue(QStringLiteral("ui/networksSubTab"), 1);
        NetworksPage old(m_app.core, m_app.mw);
        QCOMPARE(old.currentTab(), QStringLiteral("overview"));
        old.selectSubTab(QStringLiteral("web"));
        QCOMPARE(s->value(QStringLiteral("ui/networksSubTab")).toInt(), 1);
        page()->selectSubTab(QStringLiteral("overview"));
    }

    void theStripInANarrowWindow()
    {
        TabStrip s;
        s.setStretch(true);
        s.setTwoRows(true);
        for (int i = 0; i < 12; ++i) s.addTab(QStringLiteral("BitTorrent"));
        QCOMPARE(s.rowsFor(S(1400)), 1);
        QCOMPARE(s.rowsFor(S(600)), 2);
        s.setFixedHeight(s.heightFor(S(600)));
        s.resize(S(600), s.heightFor(S(600)));
        s.show();   // a widget that was never shown gets its size event late
        QCOMPARE(s.height(), 2 * S(21) + S(2));
        for (int i = 0; i < 12; ++i) {
            QVERIFY(s.rect().contains(s.tabButton(i)->geometry()));
            for (int k = i + 1; k < 12; ++k) QVERIFY(!s.tabButton(i)->geometry().intersects(s.tabButton(k)->geometry()));
        }
        QCOMPARE(s.tabButton(6)->y() > s.tabButton(5)->y(), true);
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstNetworkTabs t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_network_tabs.moc"

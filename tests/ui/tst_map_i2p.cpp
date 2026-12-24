// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "I2P" of the Networks page with the demo core: its charts, its list, the words of the header, hidden
// addresses, Pause, the router of the user, a router that has told nothing yet, and every size and scale it has to fit.
#include <QtCore/QRegularExpression>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QPushButton>

#include "uib_helpers.h"
#include "mx/maps/i2p_map.h"
#include "mx/settings_keys.h"
#include "ui/kit/fit_check.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_manager.h"
#include "ui/kit/widgets.h"
#include "ui/models/roles.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks_page.h"

using namespace mx;
using namespace mx::ui;
namespace fig = mx::i2pmap::figure;

class TstMapI2p : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() const { return page()->tab(Net::Unknown); }
    MapCanvas *tunnels() const { return tab()->findChild<MapCanvas *>(QStringLiteral("i2pTunnels")); }
    MapCanvas *routers() const { return tab()->findChild<MapCanvas *>(QStringLiteral("i2pRouters")); }
    QString everyText() const
    {
        QStringList l{tab()->stateText()};
        const ServerModel *m = tab()->model();
        for (int r = 0; r < m->rowCount(); ++r)
            for (int c = 0; c < m->columnCount(); ++c) l << m->index(r, c).data().toString();
        for (MapCanvas *c : {tunnels(), routers()})
            for (const MapHit &h : c->hits()) l << h.id << h.tip;
        return l.join(QLatin1Char('\n'));
    }

private slots:
    void initTestCase()
    {
        m_app.start(m_dir.path());
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("i2p")));
        QVERIFY(tab() && tab()->panes() && tunnels() && routers());
    }

    void theHeader()
    {
        const QString s = tab()->stateText();
        QVERIFY2(s.startsWith(QStringLiteral("Ready, routers known: ")), qPrintable(s));
        QVERIFY2(s.contains(QStringLiteral("firewalled")) && s.contains(QStringLiteral("KB/s in, ")), qPrintable(s));
        // I2P is switched on in its settings: no box and no Connect
        QVERIFY(tab()->findChildren<QCheckBox *>().isEmpty());
        QVERIFY(!tab()->findChild<QPushButton *>(QStringLiteral("btnNetConnect_i2p")));
        QVERIFY(tab()->findChild<QPushButton *>(QStringLiteral("btnNetSettings_i2p")));
        // the same state on the strip, also after another tab was open
        page()->selectSubTab(QStringLiteral("kad"));
        tab()->refreshState();
        QCOMPARE(tab()->stateColor(), ServerModel::stateColor(ConnState::Connected));
        page()->selectSubTab(QStringLiteral("i2p"));
        QCOMPARE(tab()->stateText(), s);
    }

    void theCharts()
    {
        for (MapCanvas *c : {tunnels(), routers()}) {
            QVERIFY(c->message().isEmpty());
            QCOMPARE(c->hits().size(), 1);
            QVERIFY(c->hits().first().id.isEmpty());      // a chart is no row
        }
        const QVariantMap f = m_app.core->network()->networkMap(Net::Unknown).figures;
        const QString tip = tunnels()->hits().first().tip;
        QVERIFY2(tip.contains(QStringLiteral("Now: %1 to you, %2 from you, %3 passed on").arg(f.value(fig::In).toInt()).arg(f.value(fig::Out).toInt())
                                  .arg(f.value(fig::Transit).toInt())), qPrintable(tip));
        // every line is in the picture: its colour is there
        const QImage im = tunnels()->grab().toImage();
        for (const QString &key : {QString(keys::colors::Available), QString(keys::colors::TransferConnecting), QString(keys::colors::TransferComplete)}) {
            const QColor want = color(key);
            int have = 0;
            for (int y = 0; y < im.height(); ++y)
                for (int x = 0; x < im.width(); ++x) {
                    const QColor p = im.pixelColor(x, y);
                    have += qAbs(p.red() - want.red()) + qAbs(p.green() - want.green()) + qAbs(p.blue() - want.blue()) < 120;
                }
            QVERIFY2(have > 20, qPrintable(key));
        }
    }

    void theList()
    {
        ServerModel *m = tab()->model();
        const NetworkMap map = m_app.core->network()->networkMap(Net::Unknown);
        QCOMPARE(m->rowCount(), map.nodes.size());
        for (const MapNode &n : map.nodes) {
            const QModelIndex i = m->indexOf(n.id);
            QVERIFY(i.isValid());
            QCOMPARE(i.data().toString(), n.address.left(8) + QStringLiteral("..."));
            QCOMPARE(i.siblingAtColumn(1).data().toString(), n.kind == i2pmap::Contact ? QStringLiteral("OctoMX user") : QStringLiteral("Tracker"));
            QCOMPARE(i.siblingAtColumn(2).data().toString().isEmpty(), n.kind != i2pmap::Contact);
            QVERIFY(!i.siblingAtColumn(3).data().toString().isEmpty());
            QCOMPARE(i.siblingAtColumn(3).data(SortRole).toLongLong(), n.since);   // by time, not by its words
        }
        // no open address anywhere, and no name of a router
        const QString all = everyText();
        QVERIFY2(!QRegularExpression(QStringLiteral("\\d+\\.\\d+\\.\\d+\\.\\d+")).match(all).hasMatch(), qPrintable(all));
    }

    void hiddenAddresses()
    {
        page()->setAddressesHidden(true);
        const QString all = everyText();
        const NetworkMap map = m_app.core->network()->networkMap(Net::Unknown);
        for (const MapNode &n : map.nodes) QVERIFY2(!all.contains(n.address.left(8)), qPrintable(all));
        page()->setAddressesHidden(false);
        QVERIFY(everyText().contains(map.nodes.first().address.left(8)));
    }

    void pause()
    {
        auto *b = tab()->findChild<QPushButton *>(QStringLiteral("btnMapPause_i2p"));
        QVERIFY(b && b->isVisible());
        b->click();
        QVERIFY(tab()->isPaused());
        QVERIFY(m_app.core->network()->networkMap(Net::Unknown).figures.isEmpty());   // nobody watches
        const int draws = tunnels()->draws();
        emit m_app.core->network()->networkMapChanged(Net::Unknown);
        tunnels()->grab();
        QCOMPARE(tunnels()->draws(), draws);
        b->click();
        QVERIFY(!m_app.core->network()->networkMap(Net::Unknown).figures.isEmpty());
    }

    void whenThereIsNoChart()
    {
        NetworkView *v = tab()->view();
        NetworkMap map;
        // a router that has told nothing yet
        map.figures.insert(fig::OwnRouter, false);
        v->showMap(map, MapHistory());
        for (MapCanvas *c : {tunnels(), routers()}) QCOMPARE(c->message(), QStringLiteral("The charts fill while the I2P router runs."));
        QCOMPARE(v->headerWords(map), QString());
        // one value is no line, two are
        MapHistory h;
        h.values.insert(i2pmap::counter::Routers, {-1, 90});
        v->showMap(map, h);
        QVERIFY(!routers()->message().isEmpty());
        h.values.insert(i2pmap::counter::Routers, {-1, 90, 95});
        v->showMap(map, h);
        QVERIFY(routers()->message().isEmpty());
        // the user's own router tells none, whatever the hour before it had
        map.figures.insert(fig::OwnRouter, true);
        v->showMap(map, h);
        for (MapCanvas *c : {tunnels(), routers()}) QCOMPARE(c->message(), QStringLiteral("Your own router shows its tunnels itself."));
        // switched off: what the tab says stays
        v->showMessage(QStringLiteral("I2P is switched off."));
        v->showMap(NetworkMap(), h);
        QCOMPARE(routers()->message(), QStringLiteral("I2P is switched off."));
        page()->selectSubTab(QStringLiteral("overview"));
        page()->selectSubTab(QStringLiteral("i2p"));
        QVERIFY(tunnels()->message().isEmpty());
    }

    void sizes()
    {
        for (const QSize s : {QSize(1024, 689), QSize(800, 600)}) {
            m_app.mw->resize(s);
            QTest::qWait(30);
            for (MapPane *p : tab()->findChildren<MapPane *>()) {
                QVERIFY2(p->legendFits(), qPrintable(QStringLiteral("%1 at %2").arg(p->caption()).arg(s.width())));
                QVERIFY(p->content()->height() > S(60));
            }
            QVERIFY(tab()->rect().contains(tab()->panes()->parentWidget()->geometry()));
            for (const fit::Finding &x : fit::check(m_app.mw, false))
                QVERIFY2(!x.widget || !page()->isAncestorOf(x.widget) || x.kind == fit::Kind::Header, qPrintable(x.describe()));
        }
        m_app.mw->resize(1024, 689);
    }

    void everyTheme()
    {
        const QList<themes::Entry> all = themes::Manager::instance()->available();
        for (const themes::Entry &e : all) {
            QString error;
            QVERIFY2(themes::Manager::instance()->choose(e.id, &error), qPrintable(error));
            const int draws = tunnels()->draws();
            m_app.mw->grab();
            QVERIFY2(tunnels()->draws() >= draws && tunnels()->message().isEmpty(), qPrintable(e.id));
            // three lines that look different
            const QColor a = color(keys::colors::Available), b = color(keys::colors::TransferConnecting), c = color(keys::colors::TransferComplete);
            QVERIFY2(a != b && b != c && a != c, qPrintable(e.id));
        }
        QString error;
        QVERIFY2(themes::Manager::instance()->choose(QStringLiteral("classic"), &error), qPrintable(error));
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapI2p t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_i2p.moc"

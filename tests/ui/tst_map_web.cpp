// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Web" of the Networks page with the demo core (docs/designs/network-maps/web.md): the three pictures and
// the list, clicks in both, Try Now, Switch On, Switch Off and Remove, Pause, hidden addresses, every scale and theme,
// maps with nothing in them and with far too much.
#include <QtCore/QElapsedTimer>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QPushButton>

#include "uib_helpers.h"
#include "mx/maps/web_map.h"
#include "mx/settings_keys.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks_page.h"

using namespace mx;
using namespace mx::ui;
namespace wm = mx::webmap;

class TstMapWeb : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() const { return page()->tab(Net::Web); }
    MapCanvas *canvas(const char *name) const { return tab()->findChild<MapCanvas *>(QLatin1String(name)); }
    QList<MapCanvas *> canvases() const { return {canvas("mapWebSearch"), canvas("mapWebResults"), canvas("mapWebDay")}; }
    NetworkMap map() const { return m_app.core->network()->networkMap(Net::Web); }
    // the text of a list cell, by the row's id
    QString cell(const char *id, int column) const
    {
        return tab()->model()->indexOf(QLatin1String(id)).siblingAtColumn(column).data().toString();
    }
    static QStringList idsOf(MapCanvas *c)
    {
        QStringList l;
        for (const MapHit &h : c->hits()) l << h.id;
        return l;
    }
    static QString tipOf(MapCanvas *c, const char *id)
    {
        for (const MapHit &h : c->hits())
            if (h.id == QLatin1String(id)) return h.tip;
        return {};
    }
    void openTab()
    {
        m_app.start(m_dir.path());
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("web")));
        QVERIFY(tab()->panes());
    }
    enum { Name, Address, State, AnswerTime, Results, LastAnswer, NextTry };

private slots:
    void initTestCase() { openTab(); }
    void init() { page()->selectSubTab(QStringLiteral("web")); }

    void picturesAndList()
    {
        const NetworkMap m = map();
        QVERIFY(m.nodes.size() >= 8);
        QCOMPARE(tab()->model()->rowCount(), int(m.nodes.size()));       // a server and its node are one row
        QStringList ids;
        for (const MapNode &n : m.nodes) ids << n.id;
        QStringList drawn = idsOf(canvas("mapWebSearch"));
        drawn.sort();
        QStringList all = ids;
        all.sort();
        QCOMPARE(drawn, all);                                            // also those that were not asked
        ids.removeOne(QStringLiteral("second-hand"));                    // the one that is off comes last
        QCOMPARE(idsOf(canvas("mapWebDay")), ids << QStringLiteral("second-hand"));
        QCOMPARE(idsOf(canvas("mapWebResults")).size(), 4);              // those that found something
        QVERIFY(tipOf(canvas("mapWebResults"), "open-shelf").contains(QLatin1String("48 only here, 6 also")));
        QVERIFY(tipOf(canvas("mapWebResults"), "open-shelf").contains(QLatin1String("cannot be compared")));
        QVERIFY(tipOf(canvas("mapWebResults"), "torrent-library").contains(QLatin1String("more than OctoMX took")));
        const auto search = [this](const char *id) { return tipOf(canvas("mapWebSearch"), id); };
        QVERIFY(search("open-shelf").contains(QLatin1String("54 results")) && search("open-shelf").contains(QLatin1String("Done after 1")));
        QVERIFY(search("distro-tracker").contains(QLatin1String("nothing found")));
        QVERIFY(search("old-harbour").contains(QLatin1String("bot protection")));
        QVERIFY(search("anime-corner").contains(QLatin1String("not for this kind of file")));
        QVERIFY(search("second-hand").contains(QLatin1String("switched off")));
        QVERIFY(search("my-index").contains(QLatin1String("it failed before")));
        QVERIFY(tab()->stateText().contains(QLatin1String("193 results")) && tab()->stateText().contains(QLatin1String("140")));

        // the day has more rows than the results: it gets more of the height
        QVERIFY(canvas("mapWebDay")->height() > canvas("mapWebResults")->height() * 3 / 2);

        QCOMPARE(cell("open-shelf", State), QStringLiteral("Ready"));
        QVERIFY(cell("open-shelf", AnswerTime).endsWith(QLatin1String("480 ms")));
        QCOMPARE(cell("open-shelf", Results), QStringLiteral("54"));
        QCOMPARE(cell("open-shelf", LastAnswer), QStringLiteral("4 min ago"));
        QCOMPARE(cell("open-shelf", NextTry), QString());
        QCOMPARE(cell("old-harbour", State), QStringLiteral("Fails: HTTP 403, refused by the site's bot protection"));
        QCOMPARE(cell("old-harbour", AnswerTime), QString());
        QCOMPARE(cell("my-index", NextTry), QStringLiteral("in 12 min"));
        QCOMPARE(cell("second-hand", State), QStringLiteral("Switched off"));
        QCOMPARE(cell("second-hand", LastAnswer), QString());
    }

    void clicksGoBothWays()
    {
        MapCanvas *c = canvas("mapWebDay");
        const MapHit hit = c->hits().at(2);
        QTest::mouseClick(c, Qt::LeftButton, {}, c->contentsRect().topLeft() + hit.area.center().toPoint());
        QCOMPARE(tab()->list()->selectedSourceRows().size(), 1);
        QCOMPARE(tab()->model()->rowAt(tab()->list()->selectedSourceRows().first()).id, hit.id);
        for (MapCanvas *x : canvases()) QCOMPARE(x->selected(), hit.id);
        tab()->selectNode(QStringLiteral("my-index"));
        for (MapCanvas *x : canvases()) QCOMPARE(x->selected(), QStringLiteral("my-index"));
    }

    void theMenuAndTheButtons()
    {
        auto button = [this](const char *n) { return tab()->findChild<QPushButton *>(QLatin1String(n)); };
        const auto menu = [this](const char *id) {
            uib::closeMenus();
            uib::armMenu();
            tab()->showNodeMenu(QLatin1String(id), page()->mapToGlobal(QPoint(50, 50)));
            return uib::waitMenu("the menu of an index");
        };
        // built in: no Remove. It works, so there is nothing to try
        QMenu *m = menu("open-shelf");
        QVERIFY(m);
        QVERIFY(!uib::menuAction(m, QStringLiteral("Remove"))->isEnabled());
        QVERIFY(!uib::menuAction(m, QStringLiteral("Try Now"))->isEnabled());
        QVERIFY(uib::menuAction(m, QStringLiteral("Switch Off"))->isEnabled());
        QVERIFY(!button("btnSrvRemove_web")->isEnabled());
        // installed by the user, and it fails
        m = menu("my-index");
        QVERIFY(m);
        QVERIFY(uib::menuAction(m, QStringLiteral("Remove"))->isEnabled());
        QVERIFY(button("btnSrvRemove_web")->isEnabled());
        QAction *now = uib::menuAction(m, QStringLiteral("Try Now"));
        QVERIFY(now->isEnabled() && !now->toolTip().isEmpty());
        now->trigger();                            // the demo's index answers at once
        uib::closeMenus();
        QTRY_VERIFY(!cell("my-index", State).startsWith(QLatin1String("Fails")));
        // Switch Off and Switch On say so in the list at once
        tab()->selectNode(QStringLiteral("free-swarm"));
        button("btnSrvDisconnect_web")->click();
        QTRY_COMPARE(cell("free-swarm", State), QStringLiteral("Switched off"));
        QVERIFY(!button("btnSrvDisconnect_web")->isEnabled());
        button("btnSrvConnect_web")->click();
        QTRY_COMPARE(cell("free-swarm", State), QStringLiteral("Ready"));
    }

    void pause()
    {
        auto *b = tab()->findChild<QPushButton *>(QStringLiteral("btnMapPause_web"));
        QVERIFY(b && !b->isHidden());
        b->click();
        const int before = canvas("mapWebSearch")->draws();
        emit m_app.core->network()->networkMapChanged(Net::Web);
        canvas("mapWebSearch")->grab();
        QCOMPARE(canvas("mapWebSearch")->draws(), before);
        b->click();
        canvas("mapWebSearch")->grab();
        QVERIFY(canvas("mapWebSearch")->draws() > before);
    }

    void hiddenAddresses()
    {
        page()->setAddressesHidden(true);
        QStringList texts;
        for (int r = 0; r < tab()->model()->rowCount(); ++r)
            for (int c = 0; c < tab()->model()->columnCount(); ++c) texts << tab()->model()->index(r, c).data().toString();
        for (MapCanvas *c : canvases())
            for (const MapHit &h : c->hits()) texts << h.tip;
        for (const QString &t : std::as_const(texts)) QVERIFY2(!t.contains(QLatin1String(".example")), qPrintable(t));
        page()->setAddressesHidden(false);
        QVERIFY(cell("open-shelf", Address).contains(QLatin1String(".example")));
    }

    void everyScaleAndTheme()
    {
        for (const int percent : {125, 150, 200, 100}) {       // 100 last: the tests below go on with it
            m_app.stop();
            setUiScale(percent / 100.0);                       // before the widgets are made
            openTab();
            for (const char *theme : {"light", "dark"}) {
                m_app.core->settings()->setValue(keys::ui::ColorTheme, QString::fromLatin1(theme));
                for (const QSize size : {QSize(800, 600), QSize(1024, 689)}) {
                    m_app.mw->resize(size * percent / 100);
                    QTest::qWait(20);
                    for (MapCanvas *c : canvases()) {
                        const QRectF all(QPointF(0, 0), QSizeF(c->contentsRect().size()));
                        const QString where = QStringLiteral("%1 at %2 %, %3 px").arg(c->objectName()).arg(percent).arg(size.width());
                        QVERIFY2(!c->hits().isEmpty(), qPrintable(where));
                        for (const MapHit &h : c->hits()) QVERIFY2(all.contains(h.area), qPrintable(where + QLatin1Char(' ') + h.id));
                    }
                    for (MapPane *p : tab()->findChildren<MapPane *>())
                        QVERIFY2(p->legendFits(), qPrintable(QStringLiteral("%1 at %2 %, %3 px").arg(p->caption()).arg(percent).arg(size.width())));
                }
            }
        }
    }

    void nothingToShow()
    {
        NetworkView *v = tab()->view();
        // no search yet: a sentence, and the day all the same
        NetworkMap m = map();
        m.runs.clear();
        v->showMessage(QString());
        v->showMap(m, {});
        QVERIFY(canvas("mapWebSearch")->message().contains(QLatin1String("Search for something")));
        QVERIFY(!canvas("mapWebResults")->message().isEmpty());
        QVERIFY(canvas("mapWebDay")->message().isEmpty() && !canvas("mapWebDay")->hits().isEmpty());
        QVERIFY(v->headerWords(m).isEmpty());
        // switched off: the words of the frame stay
        v->showMessage(QStringLiteral("Web is switched off."));
        v->showMap(NetworkMap(), {});
        for (MapCanvas *c : canvases()) QCOMPARE(c->message(), QStringLiteral("Web is switched off."));
        // a search that found nothing, and one nobody was asked
        m = map();
        for (MapStep &s : m.runs.first().steps) s.results = 0;
        v->showMessage(QString());
        v->showMap(m, {});
        QVERIFY(canvas("mapWebResults")->hits().isEmpty());
        for (MapStep &s : m.runs.first().steps) s.state = wm::NotAsked;
        m.runs.first().asked = 0;
        m.runs.first().ended = m.runs.first().started;
        v->showMap(m, {});
        QCOMPARE(canvas("mapWebSearch")->hits().size(), m.nodes.size());
        for (MapCanvas *c : canvases()) c->grab();
    }

    // a search under way, one cut off, an index that is gone, a day that began an hour ago
    void searchesThatAreNotDone()
    {
        NetworkMap m = map();
        MapRun &r = m.runs.first();
        r.ended = 0;
        r.steps[0].state = wm::Waiting;
        r.steps[0].extra.remove(wm::Ended);
        r.steps[1].state = wm::OutOfTime;
        r.steps[2].state = wm::Stopped;
        r.steps[4].node = QStringLiteral("gone");
        r.steps[4].extra.insert(wm::Name, QStringLiteral("Gone Index"));
        m.figures.insert(wm::CountsSince, m.taken - 3600 * 1000);
        tab()->view()->showMessage(QString());
        tab()->view()->showMap(m, {});
        MapCanvas *c = canvas("mapWebSearch");
        QVERIFY(tipOf(c, "open-shelf").contains(QLatin1String("54 results so far")));
        QVERIFY(tipOf(c, "torrent-library").contains(QLatin1String("then out of time")));
        QVERIFY(tipOf(c, "free-swarm").contains(QLatin1String("then stopped")));
        QVERIFY(tipOf(c, "").contains(QLatin1String("Gone Index")));      // no row to select
        bool since = false;
        for (MapPane *p : tab()->findChildren<MapPane *>()) since |= p->caption().contains(QLatin1String("counted since"));
        QVERIFY(since);
        c->grab();
    }

    void manyIndexesAreDrawnFast()
    {
        NetworkMap m = map();
        const MapNode node = m.nodes.first();
        const MapStep step = m.runs.first().steps.first();
        for (int i = int(m.nodes.size()); i < kMapMaxNodes; ++i) {
            MapNode n = node;
            n.id = QStringLiteral("many%1").arg(i);
            m.nodes << n;
            if (i >= kMapMaxSteps) continue;
            MapStep s = step;
            s.node = n.id;
            m.runs.first().steps << s;
        }
        tab()->view()->showMessage(QString());
        tab()->view()->showMap(m, {});
        QElapsedTimer t;
        t.start();
        for (MapCanvas *c : canvases()) c->hits();
        const qint64 ms = t.elapsed();
        QVERIFY2(ms < 100, qPrintable(QString::number(ms)));              // 30 ms on a quiet machine
        QVERIFY(canvas("mapWebDay")->hits().size() < 100);                // what does not fit is left out, and said
    }

    void removeAsksFirst()
    {
        page()->selectSubTab(QStringLiteral("overview"));
        page()->selectSubTab(QStringLiteral("web"));
        tab()->selectNode(QStringLiteral("my-index"));
        bool asked = false;
        QTimer::singleShot(50, this, [&asked] {
            if (QWidget *w = QApplication::activeModalWidget()) {
                asked = true;
                QTest::keyClick(w, Qt::Key_Escape);
            }
        });
        tab()->findChild<QPushButton *>(QStringLiteral("btnSrvRemove_web"))->click();
        QVERIFY(asked);
        bool there = false;
        for (const ServerEntry &e : m_app.core->network()->servers(Net::Web)) there |= e.id == QLatin1String("my-index");
        QVERIFY(there);                            // Cancel: it stays
    }

    void cleanupTestCase() { m_app.stop(); }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapWeb t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_web.moc"

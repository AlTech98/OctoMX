// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the tab "Kad" (src/ui/pages/maps/view_kad.cpp) with the demo core: the contacts in the list and in
// the routing table, the lookups and the path of the chosen one, hidden addresses, the sentences instead of a picture,
// every scale and both kinds of theme, and what a large table costs to draw.
#include <QtCore/QRegularExpression>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QPushButton>

#include "mx/maps/kad_map.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/widgets.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks_page.h"
#include "uib_helpers.h"

using namespace mx;
using namespace mx::ui;
namespace km = mx::kadmap;

class TstMapKad : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    NetworkTab *m_tab = nullptr;
    MapCanvas *m_table = nullptr, *m_path = nullptr;
    MxListView *m_runs = nullptr;

    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkMap map() const { return m_app.core->network()->networkMap(Net::Kad); }
    MapPane *paneOf(QWidget *content) const { return qobject_cast<MapPane *>(content->parentWidget()); }
    static QStringList tips(MapCanvas *c)
    {
        QStringList l;
        for (const MapHit &h : c->hits()) l << h.tip;
        return l;
    }
    void click(MapCanvas *c, const QRectF &area) { QTest::mouseClick(c, Qt::LeftButton, {}, (area.center() + c->contentsRect().topLeft()).toPoint()); }

    void open()
    {
        m_app.start(m_dir.path());
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("kad")));
        m_tab = page()->tab(Net::Kad);
        QTRY_VERIFY(m_tab->panes());
        m_table = m_tab->findChild<MapCanvas *>(QStringLiteral("kadTable"));
        m_path = m_tab->findChild<MapCanvas *>(QStringLiteral("kadPath"));
        m_runs = m_tab->findChild<MxListView *>(QStringLiteral("kadLookups"));
        QVERIFY(m_table && m_path && m_runs);
        QTest::qWait(50);
        if (S(100) != 100) return;                                      // the window opens too small for the others
        // the panes have the shares they were given, not those of a window that was still small
        QVERIFY2(qAbs(paneOf(m_table)->width() - paneOf(m_path)->width()) < 60, qPrintable(QStringLiteral("%1, %2").arg(paneOf(m_table)->width()).arg(paneOf(m_path)->width())));
        QVERIFY2(paneOf(m_table)->height() > paneOf(m_runs)->height(), qPrintable(QStringLiteral("%1, %2").arg(paneOf(m_table)->height()).arg(paneOf(m_runs)->height())));
    }

private slots:
    void initTestCase() { open(); }

    void theList()
    {
        const NetworkMap m = map();
        QVERIFY(m.nodes.size() > 500);
        const ServerModel *l = m_tab->model();
        for (const ServerEntry &e : m_app.core->network()->servers(Net::Kad)) QVERIFY(l->indexOf(e.id).isValid());
        QStringList titles;
        for (int i = 0; i < l->columnCount(); ++i) titles << l->headerData(i, Qt::Horizontal, Qt::DisplayRole).toString();
        QCOMPARE(titles, (QStringList{QStringLiteral("ID"), QStringLiteral("Kind"), QStringLiteral("Bits"), QStringLiteral("Address"), QStringLiteral("Version"),
                                      QStringLiteral("Known for"), QStringLiteral("Since"), QStringLiteral("Last answer")}));
        const MapNode &n = m.nodes.first();
        const QModelIndex i = l->indexOf(n.id);
        QVERIFY(i.isValid());
        QCOMPARE(i.sibling(i.row(), 0).data().toString(), n.extra.value(km::kId).toString().left(8).toUpper());
        QCOMPARE(i.sibling(i.row(), 1).data().toString(), QStringLiteral("Contact"));
        QCOMPARE(i.sibling(i.row(), 3).data().toString(), n.address);
        const QModelIndex boot = l->indexOf(QStringLiteral("203.0.113.250:4672"));
        QCOMPARE(boot.sibling(boot.row(), 1).data().toString(), QStringLiteral("Bootstrap node"));
        QVERIFY(m_tab->stateText().contains(QStringLiteral("about 418")));
        for (int r = 0; r < l->rowCount(); ++r) {                       // a row that is neither says nothing
            const NetRow row = l->rowAt(l->index(r, 0));
            QCOMPARE(l->index(r, 1).data().toString() == QStringLiteral("Contact"), row.hasNode && !(row.hasServer && row.server.isStatic));
        }
    }

    void theRoutingTableHasEveryContact()
    {
        const NetworkMap m = map();
        QSet<QString> drawn;
        int zones = 0;
        const QRectF all(QPointF(0, 0), QSizeF(m_table->contentsRect().size()));
        for (const MapHit &h : m_table->hits()) {
            QVERIFY(all.contains(h.area));
            QVERIFY(!h.tip.isEmpty());
            if (h.id.isEmpty()) ++zones;
            else drawn << h.id;
        }
        QCOMPARE(drawn.size(), m.nodes.size());
        QCOMPARE(zones, km::zonesFromVariant(m.figures.value(km::kZones)).size());
        // a click on a contact selects its row, a click on the row marks the contact
        const MapHit one = m_table->hits().at(m_table->hits().size() / 2);
        const MapHit hit = one.id.isEmpty() ? m_table->hits().at(m_table->hits().size() / 2 + 1) : one;
        click(m_table, hit.area);
        QCOMPARE(m_tab->list()->selectedSourceRows().size(), 1);
        QCOMPARE(m_tab->model()->rowAt(m_tab->list()->selectedSourceRows().first()).id, hit.id);
        const QString other = m.nodes.last().id;
        m_tab->selectNode(other);
        QCOMPARE(m_table->selected(), other);
        QCOMPARE(m_path->selected(), other);
        m_tab->selectNode(QString());
    }

    void thePathOfALookup()
    {
        const NetworkMap m = map();
        QCOMPARE(m_runs->model()->rowCount(), m.runs.size());
        // nothing chosen: the newest search
        const MapRun &search = m.runs.first();
        QCOMPARE(search.kind, int(km::Search));
        QVERIFY(paneOf(m_path)->caption().contains(search.subject));
        QCOMPARE(m_path->hits().size(), search.steps.size());
        QSet<int> states;                                               // the demo shows everything the legend names
        for (const MapStep &s : search.steps) states << s.state;
        QCOMPARE(states.size(), int(km::StepStates));
        const QRectF all(QPointF(0, 0), QSizeF(m_path->contentsRect().size()));
        for (const MapHit &h : m_path->hits()) QVERIFY(all.contains(h.area));
        // what a dot says
        for (const MapStep &s : search.steps) {
            if (s.results < 2) continue;
            const auto h = std::find_if(m_path->hits().begin(), m_path->hits().end(), [&](const MapHit &x) { return x.id == s.node; });
            QVERIFY(h != m_path->hits().end());
            QVERIFY(h->tip.contains(s.node) && h->tip.contains(s.from));
            QVERIFY2(h->tip.contains(QStringLiteral("%1 result").arg(s.results)), qPrintable(h->tip));
            break;
        }
        // a click in the list of lookups
        for (int i = 0; i < m.runs.size(); ++i) {
            m_runs->selectRow(m_runs->model()->index(i, 0));
            QCOMPARE(m_path->hits().size(), m.runs.at(i).steps.size());
            if (!m.runs.at(i).subject.isEmpty()) QVERIFY(paneOf(m_path)->caption().contains(m.runs.at(i).subject));
        }
        m_runs->clearSelection();
        QVERIFY(paneOf(m_path)->caption().contains(search.subject));
    }

    void theChosenLookupStaysChosen()
    {
        NetworkView *v = m_tab->view();
        NetworkMap m = map();
        m_runs->selectRow(m_runs->model()->index(2, 0));
        const QString subject = m.runs.at(2).subject;
        MapRun fresh = m.runs.first();
        fresh.id = QStringLiteral("9999");
        fresh.subject = QStringLiteral("a newer one");
        m.runs.prepend(fresh);
        m.runs.removeLast();
        v->showMap(m, {});
        QVERIFY(paneOf(m_path)->caption().contains(subject));
        QCOMPARE(m_runs->selectedSourceRows().size(), 1);
        QCOMPARE(m_runs->selectedSourceRows().first().row(), 3);
        // it is gone: the newest search again
        m.runs.removeAt(3);
        v->showMap(m, {});
        m_runs->clearSelection();
        QVERIFY(paneOf(m_path)->caption().contains(fresh.subject));
        // one that nobody recorded, and none at all
        m.runs = {fresh};
        m.runs.first().steps.clear();
        v->showMap(m, {});
        m_runs->selectRow(m_runs->model()->index(0, 0));
        QVERIFY(m_path->message().contains(QStringLiteral("not recorded")));
        v->showMap({}, {});
        QVERIFY(m_path->message().startsWith(QStringLiteral("Search for something")));
        QVERIFY(m_table->hits().isEmpty());
        v->showMap(map(), {});
        QVERIFY(m_path->message().isEmpty());
    }

    void hiddenAddresses()
    {
        page()->setAddressesHidden(true);
        static const QRegularExpression address(QStringLiteral("\\d+\\.\\d+\\.\\d+\\.\\d+"));
        const NetworkMap m = map();
        const QStringList texts = tips(m_table) + tips(m_path);
        for (const QString &t : texts) QVERIFY2(!t.contains(address), qPrintable(t));
        const QString id = m.nodes.first().extra.value(km::kId).toString().left(8).toUpper();
        QVERIFY(!texts.join(QLatin1Char(' ')).contains(id));
        const ServerModel *l = m_tab->model();
        for (int r = 0; r < l->rowCount(); ++r)
            for (int c = 0; c < l->columnCount(); ++c) {
                const QString t = l->index(r, c).data().toString();
                QVERIFY2(!t.contains(address) && t != id, qPrintable(t));
            }
        page()->setAddressesHidden(false);
        QVERIFY(tips(m_table).join(QLatin1Char(' ')).contains(id));
    }

    void switchedOffAndPaused()
    {
        auto *pause = m_tab->findChild<QPushButton *>(QStringLiteral("btnMapPause_kad"));
        QVERIFY(pause && pause->isVisible());
        pause->click();
        QVERIFY(!m_table->hits().isEmpty());                            // the picture stays
        pause->click();
        QVERIFY(!m_table->hits().isEmpty());
        m_app.core->network()->setEnabled(Net::Kad, false);
        m_app.mw->showPage(QStringLiteral("search"));
        m_app.mw->showPage(QStringLiteral("networks"));
        QTRY_VERIFY(m_table->message().contains(QStringLiteral("switched off")));
        QCOMPARE(m_path->message(), m_table->message());
        m_app.core->network()->setEnabled(Net::Kad, true);
        m_app.mw->showPage(QStringLiteral("search"));
        m_app.mw->showPage(QStringLiteral("networks"));
        QTRY_VERIFY(m_table->message().isEmpty());
    }

    void everySizeAndTheme_data()
    {
        QTest::addColumn<double>("scale");
        for (const double f : {1.25, 1.5, 2.0, 1.0}) QTest::addRow("%d %%", int(f * 100)) << f;
    }
    void everySizeAndTheme()
    {
        QFETCH(double, scale);
        m_app.stop();                                                   // the scale is set before there are widgets
        setUiScale(scale);
        open();
        if (QTest::currentTestFailed()) return;
        for (const char *theme : {"light", "dark"}) {
            m_app.core->settings()->setValue(QStringLiteral("ui/colorTheme"), QLatin1String(theme));
            for (const QSize s : {QSize(800, 600), QSize(1600, 1000), QSize(1024, 689)}) {
                m_app.mw->resize(SS(s));
                QTest::qWait(20);
                QVERIFY(!m_tab->grab().isNull());
                for (MapCanvas *c : {m_table, m_path}) {
                    const MapPane *pane = paneOf(c);
                    const QString where = QStringLiteral("%1, %2 px, %3: %4 px").arg(QLatin1String(theme)).arg(s.width()).arg(c->objectName()).arg(pane->width());
                    const QRectF all(QPointF(0, 0), QSizeF(c->contentsRect().size()));
                    QVERIFY2(!c->hits().isEmpty(), qPrintable(where));
                    for (const MapHit &h : c->hits()) QVERIFY2(all.contains(h.area), qPrintable(where));
                    QVERIFY2(pane->legendFits(), qPrintable(where));
                }
            }
        }
    }

    void aLargeTableIsDrawnFast()
    {
        NetworkMap m = map();
        QList<km::Zone> zones;                                          // as deep as a table gets, with 5 zones a level
        for (int level = 31; level >= 4; --level)
            for (int i = level == 31 ? 0 : 5; i < (level == 4 ? 16 : 10); ++i) {
                km::Zone z;
                z.level = level;
                z.prefix = quint32(i) << (32 - level);
                for (int k = 0; k < 10; ++k) ++z.contacts[k % km::ContactStates];
                zones << z;
            }
        m.figures.insert(km::kZones, km::zonesToVariant(zones));
        m.nodesLeftOut = int(zones.size()) * 10 - int(m.nodes.size());
        MapRun r = m.runs.first();
        const QList<MapStep> some = r.steps;
        while (r.steps.size() < kMapMaxSteps) r.steps << some.at(r.steps.size() % some.size());
        r.stepsLeftOut = 12;
        m.runs = {r};
        m_tab->view()->showMap(m, {});
        QElapsedTimer t;
        t.start();
        QCOMPARE(m_path->hits().size(), kMapMaxSteps);
        const qint64 path = t.restart();
        QVERIFY(m_table->hits().size() >= zones.size());
        qInfo("%d zones: %lld ms, %d steps: %lld ms", int(zones.size()), t.elapsed(), kMapMaxSteps, path);
        QVERIFY(t.elapsed() < 200 && path < 200);
        m_tab->view()->showMap(map(), {});
    }

    void cleanupTestCase() { m_app.stop(); }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapKad t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_kad.moc"

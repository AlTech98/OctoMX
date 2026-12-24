// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the tab "Ed3k" (docs/designs/network-maps/ed3k.md) with the demo core: what is drawn, the list,
// clicks, the words, hidden addresses, every scale and theme, a very large map.
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>

#include "mx/maps/ed3k_map.h"
#include "mx/services.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme_manager.h"
#include "ui/kit/widgets.h"
#include "ui/models/server_model.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks_page.h"
#include "uib_helpers.h"

using namespace mx;
using namespace mx::ui;
namespace m = mx::ed3kmap;

class TstMapEd3k : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    int m_starts = 0;

    NetworksPage *page() { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() { return page()->tab(Net::Ed3k); }
    MapCanvas *canvas(const char *name) { return tab()->findChild<MapCanvas *>(QLatin1String(name)); }
    MapCanvas *links() { return canvas("mapEd3kConnections"); }
    MapCanvas *table() { return canvas("mapEd3kTable"); }
    MapCanvas *files() { return canvas("mapEd3kFiles"); }
    void open()
    {
        m_app.start(m_dir.filePath(QStringLiteral("p%1").arg(++m_starts)));
        m_app.mw->resize(S(1024), S(689));                        // start() knows nothing of the scale
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("ed3k")));
        QVERIFY(tab()->panes());
        QTRY_VERIFY(!links()->hits().isEmpty());
    }
    void again(double scale)
    {
        m_app.stop();
        Fonts::instance()->attach(nullptr);
        setUiScale(scale);
        installClassicLook(qApp);
        open();
    }
    QString cell(const QString &id, int column)
    {
        const QModelIndex i = tab()->model()->indexOf(id);
        return i.isValid() ? i.siblingAtColumn(column).data().toString() : QStringLiteral("no row");
    }
    static MapNode node(int i, int kind, bool open, int state)
    {
        MapNode n;
        n.id = QStringLiteral("%1").arg(i * 7919 + 1, 32, 16, QLatin1Char('0'));
        n.kind = kind;
        n.state = state;
        n.name = QStringLiteral("OctoMX 6.13");
        n.address = QStringLiteral("192.0.2.%1:%2").arg(i % 250).arg(4000 + i);
        n.since = QDateTime::currentMSecsSinceEpoch() - 60000 - i;
        if (open) n.extra.insert(m::Open, true);
        n.extra.insert(m::Roles, kind == m::User ? m::RoleUser : m::RoleRouter);
        if (state) for (int b = 0; b < 8; ++b) n.place += char((i * 2654435761u) >> (b % 4 * 8));
        return n;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        open();
    }
    void cleanupTestCase() { m_app.stop(); }

    void whatTheDemoShows()
    {
        const NetworkMap map = m_app.core->network()->networkMap(Net::Ed3k);
        int open = 0, contacts = 0;
        QStringList ids;
        for (const MapNode &n : map.nodes) {
            contacts += n.state != m::NotInTable;
            if (!n.extra.value(m::Open).toBool()) continue;
            ++open;
            ids << n.id;
        }
        QCOMPARE(links()->hits().size(), open + 1);               // and you
        QCOMPARE(table()->hits().size(), contacts);
        QCOMPARE(files()->hits().size(), 3);
        // the list: the open connections, and the nodes the user added; not the whole routing table
        for (const QString &id : std::as_const(ids)) QVERIFY2(tab()->model()->indexOf(id).isValid(), qPrintable(id));
        QCOMPARE(tab()->model()->rowCount(), open + 1);           // one added node is not connected
        QVERIFY(tab()->stateText().contains(QStringLiteral("62 nodes, 1 index node")));
        QVERIFY2(tab()->stateText().contains(QStringLiteral("reached through 2 relay")), qPrintable(tab()->stateText()));
        // every dot is in the picture, and none of the large ones lies on another
        QList<QRectF> large;
        for (const MapHit &h : links()->hits()) {
            QVERIFY2(QRectF(links()->contentsRect()).contains(h.area), qPrintable(h.tip));
            if (h.area.width() < S(12)) continue;
            for (const QRectF &o : std::as_const(large)) QVERIFY(!o.intersects(h.area));
            large << h.area;
        }
        QCOMPARE(large.size(), 4);
    }

    void whatEachConnectionIsFor()
    {
        const NetworkMap map = m_app.core->network()->networkMap(Net::Ed3k);
        QStringList words;
        for (const MapNode &n : map.nodes)
            if (n.extra.value(m::Open).toBool() && n.kind <= m::User) words << cell(n.id, 3) + QStringLiteral(": ") + cell(n.id, 4);
        for (const char *w : {"Relay: holds a place for you", "Index node: for searches and your records", "User: you download Big Buck Bunny.mkv",
                              "User: you wait for Big Buck Bunny.mkv", "User: downloads Elephants Dream.mkv from you, introduced by relay 1",
                              "User: waits for Elephants Dream.mkv, introduced by relay 1"})
            QVERIFY2(words.contains(QLatin1String(w)), qPrintable(QLatin1String(w) + QStringLiteral(" in ") + words.join(QLatin1Char('\n'))));
        // the node the user added that is not connected
        const QList<ServerEntry> added = m_app.core->network()->servers(Net::Ed3k);
        QCOMPARE(added.size(), 2);
        QCOMPARE(cell(added.at(1).id, 4), QStringLiteral("added by you, not connected"));
        QCOMPARE(cell(added.at(1).id, 6), QString());
    }

    void aClickSelects()
    {
        for (MapCanvas *c : {links(), table()}) {
            MapHit hit;
            for (const MapHit &h : c->hits())
                if (!h.id.isEmpty() && h.id != links()->selected()) hit = h;
            QVERIFY(!hit.id.isEmpty());
            QTest::mouseClick(c, Qt::LeftButton, {}, hit.area.center().toPoint());
            const QString id = c->selected();                     // two small ones may meet: the one that was hit
            QVERIFY(!id.isEmpty());
            QCOMPARE(links()->selected(), id);
            QCOMPARE(table()->selected(), id);
            const QModelIndexList rows = tab()->list()->selectionModel()->selectedRows();
            QCOMPARE(rows.size(), 1);
            QCOMPARE(tab()->list()->mapToSource(rows.first()).row(), tab()->model()->indexOf(id).row());
        }
        // and the other way round
        const QString id = m_app.core->network()->servers(Net::Ed3k).first().id;
        tab()->selectNode(id);
        QCOMPARE(links()->selected(), id);
    }

    void aNodeAddedByItsLinkHasItsRow()
    {
        const int before = tab()->model()->rowCount();
        m_app.core->network()->addServer(Net::Ed3k, QStringLiteral("ed3k:node:test"));
        QCOMPARE(tab()->model()->rowCount(), before + 1);
    }

    void hiddenAddresses()
    {
        const NetworkMap map = m_app.core->network()->networkMap(Net::Ed3k);
        QStringList secrets{map.figures.value(m::OwnId).toString(), map.figures.value(m::OwnAddress).toString()};
        for (const MapNode &n : map.nodes) secrets << n.id.left(12) << n.address;
        const auto shown = [&] {
            QString all;
            for (MapCanvas *c : {links(), table(), files()})
                for (const MapHit &h : c->hits()) all += h.tip + QLatin1Char('\n');
            const ServerModel *l = tab()->model();
            for (int r = 0; r < l->rowCount(); ++r)
                for (int c = 0; c < l->columnCount(); ++c)
                    for (int role : {int(Qt::DisplayRole), int(Qt::ToolTipRole)}) all += l->index(r, c).data(role).toString() + QLatin1Char('\n');
            return all;
        };
        QVERIFY(shown().contains(secrets.first()));
        page()->setAddressesHidden(true);
        const QString text = shown();
        page()->setAddressesHidden(false);
        for (const QString &s : std::as_const(secrets)) QVERIFY2(!text.contains(s), qPrintable(s));
        QVERIFY(shown().contains(secrets.last()));
    }

    void theWordsOfAnEmptyMap()
    {
        NetworkView *v = tab()->view();
        NetworkMap map;
        map.net = Net::Ed3k;
        v->showMap(map, {});
        QCOMPARE(links()->message(), QStringLiteral("Not connected"));
        QCOMPARE(v->headerWords(map), QString());
        // started, and nobody is there yet
        map.figures = {{m::ReachNow, int(m::ReachUnknown)}, {m::Reachable, true}, {m::CanStore, false}, {m::FilesRead, 0}, {m::FilesWaiting, 0}};
        v->showMessage(QString());                                // as the tab does before every map
        v->showMap(map, {});
        QCOMPARE(links()->message(), QString());
        QCOMPARE(links()->hits().size(), 1);                      // you
        QCOMPARE(table()->message(), QStringLiteral("No node is known yet."));
        QCOMPARE(files()->message(), QStringLiteral("You share no files on ed3k."));
        QCOMPARE(v->headerWords(map), QString());
        // files, and too few nodes to publish them
        map.figures.insert(m::FilesRead, 3);
        map.figures.insert(m::PlacesWaiting, 3);
        v->showMap(map, {});
        QCOMPARE(files()->hits().size(), 3);
        QVERIFY2(files()->hits().at(1).tip.contains(QStringLiteral("3 waiting: too few nodes are known yet")), qPrintable(files()->hits().at(1).tip));
        // who can reach this computer
        const auto words = [&](int reach, bool reachable) {
            map.figures.insert(m::ReachNow, reach);
            map.figures.insert(m::Reachable, reachable);
            return v->headerWords(map);
        };
        QCOMPARE(words(m::ReachOpen, true), QStringLiteral("others can reach you"));
        QCOMPARE(words(m::ReachNotConfirmed, true), QStringLiteral("no relay yet"));
        QCOMPARE(words(m::ReachClosed, false), QStringLiteral("others cannot reach you"));
        v->showMap(map, {});
        QVERIFY(files()->hits().at(1).tip.contains(QStringLiteral("others cannot reach you")));
        // this computer works for others, and shares nothing of its own
        map.figures = {{m::ReachNow, int(m::ReachOpen)}, {m::Reachable, true}, {m::CanStore, true}, {m::Serves, true},
                       {m::Records, 1200}, {m::Relayed, 3}, {m::RelaySlots, 16}, {m::Answers, 40}};
        v->showMap(map, {});
        QCOMPARE(files()->message(), QString());
        QVERIFY(files()->hits().isEmpty());
    }

    void aVeryLargeMap()
    {
        NetworkMap map;
        map.net = Net::Ed3k;
        map.taken = QDateTime::currentMSecsSinceEpoch();
        map.figures = {{m::ReachNow, int(m::ReachOpen)}, {m::Reachable, true}, {m::CanStore, true}, {m::Serves, true}};
        for (int i = 0; i < kMapMaxNodes; ++i) map.nodes << node(i, i % 3 ? m::User : m::Router, true, i % 3 ? 0 : 1 + i % 2);
        map.nodesLeftOut = 500;
        NetworkView *v = tab()->view();
        v->showMessage(QString());
        qint64 best = 1000000, first = 0;
        for (int run = 0; run < 5; ++run) {                       // the best of five: other programs work here as well
            QElapsedTimer t;
            t.start();
            v->showMap(map, {});
            links()->hits();
            table()->hits();
            if (!run) first = t.elapsed();
            best = qMin(best, t.elapsed());
        }
        qInfo() << "2,000 nodes: first" << first << "ms, best of five" << best << "ms";
        QCOMPARE(links()->hits().size(), kMapMaxNodes + 1);
        QVERIFY2(best < 60, qPrintable(QString::number(best)));
        auto *pane = qobject_cast<MapPane *>(links()->parentWidget());
        QVERIFY(pane);
        QVERIFY2(pane->caption().contains(QStringLiteral("2")) && pane->caption().contains(QStringLiteral("shown")), qPrintable(pane->caption()));
    }

    void theNetworkIsOff()
    {
        // the demo core does not tell of the map when the switch is used (the real one does, within a second)
        const auto lookAgain = [this] {
            page()->selectSubTab(QStringLiteral("overview"));
            page()->selectSubTab(QStringLiteral("ed3k"));
        };
        m_app.core->network()->setEnabled(Net::Ed3k, false);
        lookAgain();
        QTRY_COMPARE(links()->message(), QStringLiteral("ed3k is switched off."));
        QCOMPARE(files()->message(), links()->message());
        m_app.core->network()->setEnabled(Net::Ed3k, true);
        m_app.core->network()->connectNetwork(Net::Ed3k);
        lookAgain();
        QTRY_COMPARE(links()->message(), QString());
    }

    void everyScaleAndTheme_data()
    {
        QTest::addColumn<double>("scale");
        QTest::addColumn<QString>("theme");
        for (const double s : {1.0, 1.25, 1.5, 2.0})
            for (const QString &t : themes::builtinIds()) QTest::addRow("%d %s", int(s * 100), qPrintable(t)) << s << t;
    }
    void everyScaleAndTheme()
    {
        QFETCH(double, scale);
        QFETCH(QString, theme);
        again(scale);
        QString why;
        QVERIFY2(themes::Manager::instance()->choose(theme, &why), qPrintable(why));
        for (const QSize s : {QSize(1024, 689), QSize(800, 600)}) {
            m_app.mw->resize(S(s.width()), S(s.height()));
            QTest::qWait(30);
            for (MapCanvas *c : {links(), table(), files()}) {
                const QImage im = c->grab().toImage();
                QVERIFY(!im.isNull());
                QVERIFY2(!c->hits().isEmpty(), qPrintable(c->objectName()));
                for (const MapHit &h : c->hits()) QVERIFY2(QRectF(c->rect()).contains(h.area), qPrintable(c->objectName() + QLatin1Char(' ') + h.tip));
                auto *pane = qobject_cast<MapPane *>(c->parentWidget());
                QVERIFY(pane);
                QVERIFY2(pane->legendFits(), qPrintable(pane->caption()));
            }
        }
        themes::Manager::instance()->choose(themes::classicId(), &why);
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapEd3k t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_ed3k.moc"

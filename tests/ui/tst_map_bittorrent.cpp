// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the tab "BitTorrent" (view_bittorrent.cpp) with the demo core: the nodes on the ring and in the
// list, the two tables, buckets, lookups, hidden addresses, no DHT, several sizes, and how long a full map takes.
#include <QtCore/QElapsedTimer>
#include <QtCore/QTemporaryDir>
#include <QtGui/QClipboard>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSplitter>

#include "uib_helpers.h"
#include "mx/maps/bittorrent_map.h"
#include "mx/settings_keys.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_draw.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks_page.h"

using namespace mx;
using namespace mx::ui;

class TstMapBittorrent : public QObject {
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> m_dir;
    uib::App m_app;
    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() const { return page()->tab(Net::BitTorrent); }
    MapCanvas *canvas(const char *name) const { return tab()->findChild<MapCanvas *>(QLatin1String(name)); }
    MxListView *lookups() const { return tab()->findChild<MxListView *>(QStringLiteral("btMapLookups")); }
    QPushButton *tableButton(int i) const { return tab()->findChild<QPushButton *>(QStringLiteral("btnDhtTable_%1").arg(i)); }
    NetworkMap map() const { return m_app.core->network()->networkMap(Net::BitTorrent); }
    void open()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        m_app.start(m_dir->path());
        m_app.mw->resize(SS(1024, 689));       // start() takes pixels: at 200 % the panes would begin squeezed and stay so
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("bittorrent")));
        QVERIFY(tab()->panes());
        QTest::qWait(20);
    }
    static QStringList ids(MapCanvas *c)
    {
        QStringList l;
        for (const MapHit &h : c->hits())
            if (!h.id.isEmpty()) l << h.id;
        return l;
    }
    int inTable(bool ipv6) const
    {
        int n = 0;
        for (const MapNode &x : map().nodes) n += x.address.startsWith(QLatin1Char('[')) == ipv6;
        return n;
    }

private slots:
    void init() { setUiScale(1.0); open(); }
    void cleanup()
    {
        uib::closeMenus();
        m_app.stop();
        setUiScale(1.0);
    }

    void theRingAndTheList()
    {
        MapCanvas *ring = canvas("btMapRing");
        QStringList drawn = ids(ring);
        QCOMPARE(int(drawn.size()), inTable(false));
        QCOMPARE(QSet<QString>(drawn.begin(), drawn.end()).size(), drawn.size());
        // every node is a row, and what the user added too; the tracker is a row and not drawn
        const QList<ServerEntry> servers = m_app.core->network()->servers(Net::BitTorrent);
        int both = 0, trackers = 0;
        for (const ServerEntry &e : servers) {
            QVERIFY2(tab()->model()->indexOf(e.id).isValid(), qPrintable(e.id));
            both += drawn.contains(e.id);
            if (!e.address.contains(QLatin1String("://"))) continue;
            ++trackers;
            QVERIFY(!drawn.contains(e.id));
            QCOMPARE(tab()->model()->indexOf(e.id).siblingAtColumn(2).data().toString(), QStringLiteral("Tracker"));
        }
        QCOMPARE(both, 1);                     // a node the user added by its address: one row
        QCOMPARE(trackers, 1);
        QCOMPARE(tab()->model()->rowCount(), int(servers.size() + map().nodes.size()) - both);
        // the closer the ID, the closer to the middle, inside the picture
        const QPointF mid = QRectF(QPointF(0, 0), ring->contentsRect().size()).center();
        QHash<QString, QByteArray> place;
        for (const MapNode &n : map().nodes) place.insert(n.id, n.place);
        QList<QPair<QByteArray, double>> all;
        for (const MapHit &h : ring->hits()) {
            QVERIFY(QRectF(QPointF(0, 0), ring->contentsRect().size()).contains(h.area));
            if (!h.id.isEmpty()) all << qMakePair(place.value(h.id), QLineF(mid, h.area.center()).length());
        }
        std::sort(all.begin(), all.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        for (int i = 1; i < all.size(); ++i) QVERIFY(all.at(i).second >= all.at(i - 1).second - 1.0);
        // a click on a dot selects its row, a click on a row puts the ring around the dot
        const MapHit hit = ring->hits().first();
        emit ring->picked(hit.id);
        const auto rows = tab()->list()->selectedSourceRows();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(tab()->model()->rowAt(rows.first()).id, hit.id);
        QCOMPARE(ring->selected(), hit.id);
        const int draws = ring->draws();
        tab()->selectNode(drawn.last());
        QCOMPARE(ring->selected(), drawn.last());
        ring->grab();
        QCOMPARE(ring->draws(), draws);        // the same table: only the ring moved
    }

    void theTwoTables()
    {
        MapCanvas *ring = canvas("btMapRing");
        QVERIFY(tableButton(0) && tableButton(1) && !tableButton(2));
        QCOMPARE(tableButton(0)->text(), QStringLiteral("IPv4"));
        QCOMPARE(tableButton(1)->text(), QStringLiteral("IPv6"));
        QVERIFY(tableButton(0)->isChecked() && !tableButton(1)->isChecked());
        QCOMPARE(lookups()->model()->rowCount(), 4);
        tableButton(1)->click();
        QVERIFY(!tableButton(0)->isChecked() && tableButton(1)->isChecked());
        QCOMPARE(int(ids(ring).size()), inTable(true));
        QCOMPARE(lookups()->model()->rowCount(), 1);
        tableButton(1)->click();               // pressed again: it stays
        QVERIFY(tableButton(1)->isChecked());
        // a row of the other table brings its picture
        QString four;
        for (const MapNode &n : map().nodes)
            if (!n.address.startsWith(QLatin1Char('['))) four = n.id;
        tab()->selectNode(four);
        QVERIFY(tableButton(0)->isChecked());
        QVERIFY(ids(ring).contains(four));
        QCOMPARE(ring->selected(), four);
        // with one table there is nothing to choose
        NetworkMap one = map();
        QVariantList tables = one.figures.value(btmap::kTables).toList();
        one.figures[btmap::kTables] = QVariantList{tables.first()};
        tab()->view()->showMap(one, {});
        QVERIFY(!tableButton(0));
    }

    void bucketsAndLookups()
    {
        const QVariantMap t = map().figures.value(btmap::kTables).toList().first().toMap();
        const QVariantList use = t.value(btmap::kInUse).toList();
        const QList<MapHit> hits = canvas("btMapBuckets")->hits();
        QCOMPARE(hits.size(), use.size());
        for (int i = 0; i < use.size(); ++i)
            QVERIFY2(hits.at(i).tip.contains(QStringLiteral("%1 of %2 places").arg(use.at(i).toInt()).arg(btmap::bucketRoom(i))), qPrintable(hits.at(i).tip));
        // a lookup has the same number in the list and at its place in the picture, also when an older one ends
        auto numberOf = [&](const QString &what) {
            for (int r = 0; r < lookups()->model()->rowCount(); ++r)
                if (lookups()->model()->index(r, 2).data().toString() == what) return lookups()->model()->index(r, 0).data().toString();
            return QString();
        };
        const QString name = QStringLiteral("Tears of Steel"), number = numberOf(name);
        QVERIFY(!number.isEmpty());
        NetworkMap less = map();
        QVERIFY(less.runs.first().subject != name);
        less.runs.removeFirst();
        tab()->view()->showMap(less, {});
        QCOMPARE(numberOf(name), number);
        bool said = false;
        for (const MapHit &h : canvas("btMapRing")->hits()) said = said || h.tip.contains(QStringLiteral("Lookup %1: Find peers, %2").arg(number, name));
        QVERIFY(said);
    }

    void hiddenAddresses()
    {
        QStringList secrets;
        for (const MapNode &n : map().nodes) secrets << n.address << QString::fromLatin1(n.extra.value(btmap::kNodeId).toByteArray().toHex()).left(12);
        for (const QVariant &t : map().figures.value(btmap::kTables).toList())
            secrets << QString::fromLatin1(t.toMap().value(btmap::kOwnId).toByteArray().toHex()).left(12) << t.toMap().value(btmap::kKey).toString();
        auto shown = [&] {
            QString all;
            for (const char *c : {"btMapRing", "btMapBuckets", "btMapMessages"})
                for (const MapHit &h : canvas(c)->hits()) all += h.tip + QLatin1Char('\n');
            for (int i = 0; tableButton(i); ++i) all += tableButton(i)->toolTip() + QLatin1Char('\n');
            for (QAbstractItemModel *m : {static_cast<QAbstractItemModel *>(tab()->model()), lookups()->model()})
                for (int r = 0; r < m->rowCount(); ++r)
                    for (int c = 0; c < m->columnCount(); ++c)
                        // the name of a node the user added is what they typed
                        if (m != tab()->model() || c != 0 || !tab()->model()->rowAt(tab()->model()->index(r, 0)).hasServer)
                            all += m->index(r, c).data().toString() + QLatin1Char('\n');
            return all.toLower();
        };
        QVERIFY(shown().contains(secrets.first().toLower()));
        page()->setAddressesHidden(true);
        const QString text = shown();
        for (const QString &s : std::as_const(secrets)) QVERIFY2(!text.contains(s.toLower()), qPrintable(s));
        page()->setAddressesHidden(false);
        QVERIFY(shown().contains(secrets.first().toLower()));
    }

    void theMenu()
    {
        tab()->showNodeMenu(ids(canvas("btMapRing")).first(), QPoint(10, 10));
        QMenu *m = uib::openMenu();
        QVERIFY(m);
        QAction *copy = uib::menuAction(m, QStringLiteral("Copy ID"));
        QVERIFY(copy && copy->isEnabled());
        copy->trigger();
        QCOMPARE(QGuiApplication::clipboard()->text().size(), 40);
    }

    void withoutADht()
    {
        // BitTorrent runs and has no DHT (a proxy, or it is off): the panes say what the network says
        tab()->view()->showMessage({});
        tab()->view()->showMap({}, {});
        for (const char *c : {"btMapRing", "btMapBuckets", "btMapMessages"}) QVERIFY(!canvas(c)->message().isEmpty());
        QCOMPARE(lookups()->model()->rowCount(), 0);
        // a DHT that has just started: a table without nodes is drawn
        tab()->view()->showMessage({});
        NetworkMap empty;
        empty.figures = {{btmap::kTables, QVariantList{QVariantMap{{btmap::kKey, QStringLiteral("192.0.2.1:6881")}, {btmap::kOwnId, QByteArray(20, 'a')}}}}};
        tab()->view()->showMap(empty, {});
        QVERIFY(canvas("btMapRing")->message().isEmpty());
        QCOMPARE(int(canvas("btMapRing")->hits().size()), 1);    // you
        // switched off: the sentence of the tab
        m_app.core->network()->setEnabled(Net::BitTorrent, false);
        tab()->redraw();
        QCOMPARE(canvas("btMapRing")->message(), QStringLiteral("BitTorrent is switched off."));
    }

    void sizes_data()
    {
        QTest::addColumn<double>("scale");
        for (double s : {1.0, 1.25, 1.5, 2.0}) QTest::newRow(qPrintable(QString::number(s))) << s;
    }
    void sizes()
    {
        QFETCH(double, scale);
        m_app.stop();
        setUiScale(scale);
        open();
        for (const QSize s : {SS(1024, 689), SS(800, 600)}) {
            m_app.mw->resize(s);
            QTest::qWait(20);
            for (MapPane *p : tab()->findChildren<MapPane *>()) {
                QVERIFY2(p->legendFits(), qPrintable(p->caption()));
                QVERIFY2(p->fontMetrics().horizontalAdvance(p->caption()) <= p->width() - S(4), qPrintable(p->caption()));
            }
            QCOMPARE(int(ids(canvas("btMapRing")).size()), inTable(false));
            QVERIFY(!canvas("btMapBuckets")->hits().isEmpty());
            // the three numbers beside each graph of the messages do not touch (its height: mapdraw::history)
            const MapCanvas *messages = canvas("btMapMessages");
            const QFontMetrics fm(messages->font());
            const int plot = messages->contentsRect().height() / 2 - 2 * fm.height() - S(8);
            const auto size = [](const QWidget *w) { return QStringLiteral("%1x%2 ").arg(w->width()).arg(w->height()); };
            QVERIFY2(plot / 2 >= fm.ascent(), qPrintable(size(m_app.mw) + size(tab()) + size(tab()->panes()) + size(messages) + QString::number(fm.ascent())));
        }
    }

    void thePanesKeepTheirSizes()
    {
        auto share = [this](const char *name) {
            const QList<int> l = tab()->findChild<QSplitter *>(QLatin1String(name))->sizes();
            return qRound(100.0 * l.at(0) / (l.at(0) + l.at(1)));
        };
        auto near = [](int a, int b) { return qAbs(a - b) <= 3; };
        QVERIFY2(near(share("btMapAcross"), 30), qPrintable(QString::number(share("btMapAcross"))));
        QVERIFY2(near(share("btMapDown"), 65), qPrintable(QString::number(share("btMapDown"))));
        QVERIFY2(near(share("btMapTop"), 45), qPrintable(QString::number(share("btMapTop"))));
        // what the user made of them is there again after a start
        auto *down = tab()->findChild<QSplitter *>(QStringLiteral("btMapDown"));
        const int all = down->sizes().at(0) + down->sizes().at(1);
        down->setSizes({all / 2, all - all / 2});
        QVERIFY(near(share("btMapDown"), 50));
        emit down->splitterMoved(all / 2, 1);
        m_app.stop();
        m_app.start(m_dir->path());
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("bittorrent")));
        QTest::qWait(20);
        QVERIFY2(near(share("btMapDown"), 50), qPrintable(QString::number(share("btMapDown"))));
        QVERIFY2(near(share("btMapTop"), 45), qPrintable(QString::number(share("btMapTop"))));
    }

    void aFullMapIsDrawnInTime()
    {
        NetworkMap m = map();
        const MapNode n = m.nodes.first();
        m.nodes.clear();
        for (int i = 0; i < kMapMaxNodes; ++i) {
            MapNode x = n;
            x.id = QString::number(i);
            x.place = QByteArray(8, '\0');
            for (int k = 0; k < 4; ++k) x.place[k] = char((i * 2654435761u) >> (24 - 8 * k));
            m.nodes << x;
        }
        tab()->view()->showMap(m, {});
        MapCanvas *ring = canvas("btMapRing");
        QElapsedTimer t;
        qint64 best = 1000;
        for (int i = 0; i < 5; ++i) {
            ring->refresh();
            t.start();
            QCOMPARE(int(ids(ring).size()), kMapMaxNodes);
            best = qMin(best, t.elapsed());
        }
        qInfo("%d nodes drawn in %lld ms", kMapMaxNodes, static_cast<long long>(best));
        QVERIFY2(best <= 30, qPrintable(QString::number(best)));
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapBittorrent t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_bittorrent.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the Rats tab with the demo core: the picture and the list belong together, every state has its word,
// distance and size say what they should, hidden addresses, Pause, empty maps, wild claims, themes and scales.
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>

#include <cmath>

#include "uib_helpers.h"
#include "mx/maps/rats_map.h"
#include "mx/settings_keys.h"
#include "ui/kit/fit_check.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_manager.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks_page.h"

using namespace mx;
using namespace mx::ui;

class TstMapRats : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() const { return page()->tab(Net::Rats); }
    NetworkService *net() const { return m_app.core->network(); }
    MapCanvas *peers() const { return tab()->findChild<MapCanvas *>(QStringLiteral("mapRatsPeers")); }
    MapCanvas *answers() const { return tab()->findChild<MapCanvas *>(QStringLiteral("mapRatsAnswers")); }
    static MapHit hitOf(MapCanvas *c, const QString &id)
    {
        for (const MapHit &h : c->hits())
            if (h.id == id) return h;
        return {};
    }
    QString cell(const QString &id, const char *title) const
    {
        const ServerModel *m = tab()->model();
        for (int c = 0; c < m->columnCount(); ++c)
            if (m->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString() == QLatin1String(title))
                return m->indexOf(id).siblingAtColumn(c).data().toString();
        return QStringLiteral("no such column");
    }
    static MapNode node(const QString &id, int ms, qint64 size, int state = ratsmap::GaveResults)
    {
        MapNode n;
        n.id = id;
        n.answerMs = ms;
        n.size = size;
        n.state = state;
        n.place = QByteArray::fromHex("2000000000000000");   // all on one ray
        return n;
    }
    static double wayOut(MapCanvas *c, const QString &id)
    {
        const QPointF d = hitOf(c, id).area.center() - QRectF(QPointF(0, 0), c->contentsRect().size()).center();
        return std::hypot(d.x(), d.y());
    }
    void openTheTab()
    {
        m_app.start(m_dir.path());
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("rats")));
        QVERIFY(tab()->panes() && peers() && answers());
    }
    void showDemo() const { tab()->view()->showMap(net()->networkMap(Net::Rats), {}); }

private slots:
    void initTestCase()
    {
        openTheTab();
    }

    void everyPeerIsADotAndARow()
    {
        const NetworkMap map = net()->networkMap(Net::Rats);
        QVERIFY(map.nodes.size() >= 15);
        QCOMPARE(tab()->model()->rowCount(), int(map.nodes.size()));   // a server and its dot are one row
        QSet<int> states;
        for (const MapNode &n : map.nodes) {
            states << n.state;
            const MapHit h = hitOf(peers(), n.id);
            QVERIFY2(!h.area.isEmpty() && h.tip.contains(n.id.left(12)), qPrintable(n.id));
            QVERIFY(QRectF(QPointF(0, 0), peers()->contentsRect().size()).contains(h.area));
            QVERIFY(!cell(n.id, "Last Search").isEmpty() && !cell(n.id, "Opened").isEmpty() && !cell(n.id, "Connected").isEmpty());
        }
        QCOMPARE(states, (QSet<int>{ratsmap::NotAsked, ratsmap::GaveResults, ratsmap::NothingNew, ratsmap::GaveNothing}));
        QCOMPARE(map.runs.size(), 1);
        for (const MapStep &s : map.runs.first().steps) QVERIFY(tab()->model()->indexOf(s.node).isValid());
        // the words of the header: the plugin's own, and what the map adds
        QVERIFY2(tab()->stateText().contains(QStringLiteral("torrents indexed")), qPrintable(tab()->stateText()));
        QVERIFY(tab()->stateText().contains(QStringLiteral("DHT nodes: 231")));
        QVERIFY(tab()->stateText().contains(QStringLiteral("you offer no index")));
    }

    void theListSaysItInWords()
    {
        const NetworkMap map = net()->networkMap(Net::Rats);
        for (const MapNode &n : map.nodes) {
            const QString last = cell(n.id, "Last Search");
            if (n.state == ratsmap::GaveResults) QVERIFY(last.contains(QStringLiteral(" new, ")));
            if (n.state == ratsmap::NothingNew) QVERIFY(last.startsWith(QStringLiteral("nothing new")));
            if (n.state == ratsmap::GaveNothing) QCOMPARE(last, QStringLiteral("gave nothing"));   // never "failed"
            if (n.state == ratsmap::NotAsked) QCOMPARE(last, QStringLiteral("not asked"));
            if (n.transport == QLatin1String("relay")) {
                QCOMPARE(cell(n.id, "Address"), QStringLiteral("through another user"));
                QCOMPARE(cell(n.id, "Link"), QStringLiteral("relayed"));
            }
            QCOMPARE(cell(n.id, "First Result").isEmpty(), n.answerMs < 0);
        }
    }

    void pictureAndList()
    {
        const QString id = net()->networkMap(Net::Rats).nodes.at(3).id;
        const QPoint at = hitOf(peers(), id).area.center().toPoint() + peers()->contentsRect().topLeft();
        QTest::mouseClick(peers(), Qt::LeftButton, {}, at);
        QCOMPARE(tab()->list()->selectedSourceRows().size(), 1);
        QCOMPARE(tab()->model()->rowAt(tab()->list()->selectedSourceRows().first()).id, id);
        QCOMPARE(peers()->selected(), id);
        QCOMPARE(answers()->selected(), id);      // the ring is in both panes
        const QString other = net()->networkMap(Net::Rats).nodes.at(5).id;
        tab()->selectNode(other);
        QCOMPARE(peers()->selected(), other);
        // the menu of a dot has the entries of its row
        uib::armMenu();
        emit peers()->menuAt(other, m_app.mw->mapToGlobal(QPoint(50, 50)));
        QMenu *m = uib::waitMenu("a dot of the Rats map");
        QVERIFY(m);
        QStringList entries;
        for (const QAction *a : m->actions())
            if (!a->isSeparator() && a->isEnabled()) entries << a->text().remove(QLatin1Char('&'));
        for (const char *want : {"Disconnect", "Copy Address", "Copy ID", "Hide Addresses"}) QVERIFY2(entries.contains(QLatin1String(want)), want);
        m->close();
        tab()->selectNode(QString());
        QVERIFY(peers()->selected().isEmpty());
    }

    void distanceIsTimeAndSizeIsTorrents()
    {
        NetworkMap map;
        map.nodes << node(QStringLiteral("fast"), 150, 1000) << node(QStringLiteral("slow"), 1500, 1000) << node(QStringLiteral("slowest"), 9000000, 1000)
                  << node(QStringLiteral("none"), -1, 1000, ratsmap::NotAsked) << node(QStringLiteral("silent"), 150, 1000, ratsmap::GaveNothing)
                  << node(QStringLiteral("unknown"), 400, -1) << node(QStringLiteral("many"), 400, 5000000)
                  << node(QStringLiteral("wild"), 400, Q_INT64_C(9000000000000000000));
        tab()->view()->showMap(map, {});
        QVERIFY(wayOut(peers(), QStringLiteral("fast")) < wayOut(peers(), QStringLiteral("slow")));
        QVERIFY(wayOut(peers(), QStringLiteral("slow")) < wayOut(peers(), QStringLiteral("slowest")));
        QVERIFY(wayOut(peers(), QStringLiteral("slowest")) < wayOut(peers(), QStringLiteral("none")));
        QCOMPARE(wayOut(peers(), QStringLiteral("silent")), wayOut(peers(), QStringLiteral("none")));
        const auto size = [&](const char *id) { return hitOf(peers(), QLatin1String(id)).area.width(); };
        QVERIFY(size("unknown") < size("fast") && size("fast") < size("many"));
        QVERIFY(size("wild") <= S(38) + 0.01);     // a claim of any number covers no more than this
        // a peer stays where it is when another one comes
        const QPointF before = hitOf(peers(), QStringLiteral("slow")).area.center();
        map.nodes.prepend(node(QStringLiteral("new one"), 7000, 9000000));
        tab()->view()->showMap(map, {});
        QCOMPARE(hitOf(peers(), QStringLiteral("slow")).area.center(), before);
        showDemo();
    }

    void whileASearchRuns()
    {
        NetworkMap map;
        map.nodes << node(QStringLiteral("aaaa"), -1, 10, ratsmap::Waiting);
        MapRun run;
        run.subject = QStringLiteral("big <b>buck</b>");
        run.started = 1000;
        MapStep s;
        s.node = QStringLiteral("aaaa");
        s.state = ratsmap::Waiting;
        run.steps << s;
        map.runs << run;
        tab()->view()->showMap(map, {});
        auto *pane = qobject_cast<MapPane *>(peers()->parentWidget());
        const auto words = [&] {
            QStringList l;
            for (const LegendEntry &e : pane->legend()) l << e.text;
            return l;
        };
        QVERIFY(words().contains(QStringLiteral("nothing yet")) && !words().contains(QStringLiteral("gave nothing")));
        QVERIFY(hitOf(answers(), QStringLiteral("aaaa")).tip.contains(QStringLiteral("nothing yet")));
        QCOMPARE(qobject_cast<MapPane *>(answers()->parentWidget())->caption(), QStringLiteral("Results for \"big <b>buck</b>\""));
        showDemo();
        QVERIFY(words().contains(QStringLiteral("gave nothing")) && !words().contains(QStringLiteral("nothing yet")));
    }

    void emptyMaps()
    {
        tab()->view()->showMap({}, {});
        QVERIFY(!peers()->message().isEmpty());
        QCOMPARE(answers()->message(), QStringLiteral("Search for something: the map shows who answers."));
        QVERIFY(peers()->hits().isEmpty());
        // peers, but no search yet: they stand on the edge and the other pane says what to do
        NetworkMap map;
        map.nodes << node(QStringLiteral("a"), -1, 10, ratsmap::NotAsked);
        tab()->view()->showMap(map, {});
        QVERIFY(peers()->message().isEmpty() && !answers()->message().isEmpty());
        showDemo();
        QVERIFY(peers()->message().isEmpty() && answers()->message().isEmpty());
        // switched off: the frame's sentence stays
        net()->setEnabled(Net::Rats, false);
        page()->selectSubTab(QStringLiteral("overview"));
        page()->selectSubTab(QStringLiteral("rats"));
        QCOMPARE(peers()->message(), QStringLiteral("Rats is switched off."));
        QCOMPARE(answers()->message(), peers()->message());
        net()->setEnabled(Net::Rats, true);
        net()->connectNetwork(Net::Rats);
        QTRY_VERIFY(net()->status(Net::Rats).state != ConnState::Disabled);
        page()->selectSubTab(QStringLiteral("overview"));
        page()->selectSubTab(QStringLiteral("rats"));
        QTRY_VERIFY(peers()->message().isEmpty());
    }

    void hiddenAddresses()
    {
        const NetworkMap map = net()->networkMap(Net::Rats);
        page()->setAddressesHidden(true);
        QStringList texts{tab()->stateText()};
        for (MapCanvas *c : {peers(), answers()})
            for (const MapHit &h : c->hits()) texts << h.tip;
        const ServerModel *m = tab()->model();
        for (int r = 0; r < m->rowCount(); ++r)
            for (int c = 0; c < m->columnCount(); ++c) texts << m->index(r, c).data().toString();
        const QString all = texts.join(QLatin1Char('\n'));
        for (const MapNode &n : map.nodes) {
            QVERIFY2(!all.contains(n.id.left(6)), qPrintable(n.id));
            QVERIFY2(n.address.isEmpty() || !all.contains(n.address.section(QLatin1Char(':'), 0, 0)), qPrintable(n.address));
        }
        page()->setAddressesHidden(false);
        QVERIFY(hitOf(peers(), map.nodes.first().id).tip.contains(map.nodes.first().address));
    }

    void pause()
    {
        auto *b = tab()->findChild<QPushButton *>(QStringLiteral("btnMapPause_rats"));
        QVERIFY(b && !b->isHidden());
        b->click();
        peers()->grab();
        const int draws = peers()->draws();
        emit net()->networkMapChanged(Net::Rats);
        peers()->grab();
        QCOMPARE(peers()->draws(), draws);
        b->click();
        peers()->grab();
        QVERIFY(peers()->draws() > draws);
    }

    void manyPeersAreDrawnFast()
    {
        NetworkMap map;
        for (int i = 0; i < kMapMaxNodes; ++i) {
            MapNode n = node(QStringLiteral("%1aaaaaaaa").arg(i, 6, 16, QLatin1Char('0')), 100 + i * 3, i * 1000);
            n.place = QByteArray::fromHex(QByteArray::number(i * 2097143u, 16).rightJustified(8, '0') + "00000000");
            map.nodes << n;
        }
        tab()->view()->showMap(map, {});
        QElapsedTimer t;
        t.start();
        QCOMPARE(peers()->hits().size(), kMapMaxNodes + 1);   // and you
        qInfo("%d peers drawn in %lld ms", kMapMaxNodes, t.elapsed());
        QVERIFY(t.elapsed() < 1000);              // measured without a load: see the line above
        showDemo();
    }

    // each theme: the picture is drawn again in its colours, and every state differs from the background
    void themes()
    {
        Settings *s = m_app.core->settings();
        for (const char *id : {"classic-light", "modern-dark", "modern-light", "classic"}) {
            const int draws = peers()->draws();
            s->setValue(QString(keys::ui::Theme), QString::fromLatin1(id));
            QTRY_COMPARE(themes::Manager::instance()->appliedId(), QString::fromLatin1(id));
            const QImage im = peers()->grab().toImage();
            QVERIFY(peers()->draws() > draws);
            const QColor back = color(keys::colors::GraphBackground);
            for (const auto &k : {keys::colors::Available, keys::colors::TransferComplete, keys::colors::TransferConnecting, keys::colors::InactiveText,
                                  keys::colors::CanJoinDownload, keys::colors::TransferPaused})
                QVERIFY2(color(k) != back, qPrintable(QLatin1String(id) + QLatin1Char(' ') + QString(k)));
            // the middle is "You"
            QCOMPARE(im.pixelColor(QRectF(peers()->contentsRect()).center().toPoint()), color(keys::colors::TransferConnecting));
        }
    }

    // at each scale, in a window of 800 and of 1024 (a new window: the scale is chosen at the start): the legends have
    // room, no text of the panes is cut, no dot leaves its pane
    void scalesAndSizes_data()
    {
        QTest::addColumn<double>("scale");
        for (const double f : {1.25, 1.5, 2.0, 1.0}) QTest::addRow("%d %%", int(f * 100)) << f;
    }
    void scalesAndSizes()
    {
        QFETCH(double, scale);
        m_app.stop();
        setUiScale(scale);
        installClassicLook(qApp);
        openTheTab();
        for (const QSize &size : {QSize(800, 600), QSize(1024, 689)}) {
            m_app.mw->resize(SS(size.width(), size.height()));
            QTest::qWait(30);
            const QRectF pane(QPointF(0, 0), peers()->contentsRect().size());
            QVERIFY(peers()->hits().size() > 15);
            for (const MapHit &h : peers()->hits()) QVERIFY2(pane.contains(h.area), qPrintable(h.tip));
            for (const MapPane *p : tab()->findChildren<MapPane *>())
                QVERIFY2(p->legendFits(), qPrintable(QStringLiteral("%1: %2 px").arg(p->caption()).arg(p->width())));
            for (const fit::Finding &f : fit::check(m_app.mw, false))
                QVERIFY2(!f.path.contains(QStringLiteral("networkPanes_rats")), qPrintable(f.describe()));
        }
    }
    void cleanupTestCase() { m_app.stop(); }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapRats t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_rats.moc"

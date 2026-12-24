// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab eD2k of the Networks page with the demo core: its panes, that picture and list are one selection, the
// columns, hidden addresses, a search that runs, empty maps, wild claims, and how long 2,000 servers take to draw.
#include <QtCore/QElapsedTimer>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QPushButton>

#include "uib_helpers.h"
#include "mx/maps/ed2k_map.h"
#include "mx/settings_keys.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks_page.h"

using namespace mx;
using namespace mx::ui;
using namespace mx::ed2kmap;

class TstMapEd2k : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    const QString m_ours = QStringLiteral("45.82.80.155:5687"), m_nordlicht = QStringLiteral("203.0.113.24:4661");
    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() const { return page()->tab(Net::ED2K); }
    MapCanvas *canvas(const char *name) const { return tab()->findChild<MapCanvas *>(QLatin1String(name) + QStringLiteral("_ed2k")); }
    NetworkMap map() const { return m_app.core->network()->networkMap(Net::ED2K); }
    void show(const NetworkMap &m)
    {
        tab()->view()->showMessage(QString());
        tab()->view()->showMap(m, {});
    }
    static MapHit hit(MapCanvas *c, const QString &id)
    {
        for (const MapHit &h : c->hits())
            if (h.id == id) return h;
        return {};
    }
    static QString tips(MapCanvas *c)
    {
        QString all;
        for (const MapHit &h : c->hits()) all += h.tip + QLatin1Char('\n');
        return all;
    }
    QString cell(const QString &id, const QString &column) const
    {
        const ServerModel *m = tab()->model();
        for (int c = 0; c < m->columnCount(); ++c)
            if (m->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString() == column)
                return m->indexOf(id).siblingAtColumn(c).data().toString();
        return QStringLiteral("no column ") + column;
    }

private slots:
    void initTestCase()
    {
        m_app.start(m_dir.path());
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("ed2k")));
        QVERIFY(tab()->panes());
        QTest::qWait(50);
    }
    void init() { show(map()); }

    void everyServerIsInThePicture()
    {
        const NetworkMap m = map();
        QVERIFY(m.nodes.size() >= 10);
        MapCanvas *c = canvas("mapServers");
        QCOMPARE(c->hits().size(), m.nodes.size());
        const QRectF all = c->contentsRect().translated(-c->contentsRect().topLeft());
        for (const MapNode &n : m.nodes) {
            const MapHit h = hit(c, n.id);
            QVERIFY2(all.contains(h.area), qPrintable(n.name));
            QVERIFY2(h.tip.contains(n.address), qPrintable(h.tip));
            QVERIFY(tab()->model()->indexOf(n.id).isValid());
        }
        // further right = slower; the silent ones right of all that answer; more users = higher
        QVERIFY(hit(c, m_nordlicht).area.center().x() < hit(c, QStringLiteral("198.51.100.189:4661")).area.center().x());
        QVERIFY(hit(c, QStringLiteral("198.51.100.189:4661")).area.right() < hit(c, QStringLiteral("203.0.113.191:4661")).area.left());
        QVERIFY(hit(c, m_ours).area.center().y() < hit(c, m_nordlicht).area.center().y());
    }

    void pictureAndListAreOne()
    {
        MapCanvas *c = canvas("mapServers"), *found = canvas("mapFound");
        QTest::mouseClick(c, Qt::LeftButton, {}, hit(c, m_nordlicht).area.center().toPoint() + c->contentsRect().topLeft());
        QCOMPARE(tab()->model()->rowAt(tab()->list()->selectedSourceRows().value(0)).id, m_nordlicht);
        QCOMPARE(c->selected(), m_nordlicht);
        QCOMPARE(found->selected(), m_nordlicht);
        tab()->selectNode(m_ours);
        QCOMPARE(c->selected(), m_ours);
        // a double click on a dot changes nothing: it would cost the login
        QSignalSpy changed(m_app.core->network(), &NetworkService::serversChanged);
        QTest::mouseDClick(c, Qt::LeftButton, {}, hit(c, m_nordlicht).area.center().toPoint() + c->contentsRect().topLeft());
        QCOMPARE(changed.count(), 0);
        tab()->selectNode(QString());
        QVERIFY(c->selected().isEmpty());
    }

    void theColumns()
    {
        QCOMPARE(cell(m_ours, QStringLiteral("Ping")), QStringLiteral("48 ms"));
        QVERIFY2(cell(m_ours, QStringLiteral("State")).startsWith(QStringLiteral("Logged in for 3 h 12 min, HighID")), qPrintable(cell(m_ours, QStringLiteral("State"))));
        QCOMPARE(cell(m_ours, QStringLiteral("Can")), QStringLiteral("obfuscation, over 4 GB, compression"));
        QCOMPARE(cell(m_nordlicht, QStringLiteral("Last answer")), QStringLiteral("6 min ago"));
        QCOMPARE(cell(m_nordlicht, QStringLiteral("State")), QStringLiteral("Answers"));
        const QString silent = QStringLiteral("198.51.100.221:4661");
        QCOMPARE(cell(silent, QStringLiteral("State")), QStringLiteral("No answer"));
        QCOMPARE(cell(silent, QStringLiteral("Ping")), QString());
        QCOMPARE(cell(silent, QStringLiteral("Last answer")), QString());
        // the demo has a HighID; with a LowID the header says what that means
        NetworkMap low = map();
        const QString words = QStringLiteral("others cannot reach you directly");
        QVERIFY(!tab()->view()->headerWords(low).contains(words));
        low.nodes.first().extra.insert(kLowId, true);
        QVERIFY(tab()->view()->headerWords(low).contains(words));
    }

    void whatWasFound()
    {
        const NetworkMap m = map();
        MapCanvas *c = canvas("mapFound");
        QVERIFY(static_cast<MapPane *>(c->parentWidget())->caption().contains(QStringLiteral("open movie")));
        QVERIFY(!c->hits().isEmpty());
        QCOMPARE(c->hits().first().id, m_ours);          // the server we are logged in to stands first
        QVERIFY2(hit(c, m_nordlicht).tip.contains(QStringLiteral("80 results, 31 of them")), qPrintable(hit(c, m_nordlicht).tip));
        QVERIFY(!hit(c, QStringLiteral("203.0.113.191:4661")).area.isValid());
        // a search that runs: whose turn has not come, and once it ended without it
        NetworkMap running = m;
        MapStep &s = running.runs.first().steps[2];
        s.state = StepNotAsked;
        s.results = 0;
        running.runs.first().ended = 0;
        const QString id = s.node;
        tab()->findChild<MapCanvas *>(QStringLiteral("mapFound_ed2k"))->resize(S(360), S(400));
        show(running);
        QVERIFY(hit(c, id).tip.contains(QStringLiteral("Not asked yet")));
        running.runs.first().ended = running.runs.first().started + 1;
        show(running);
        QVERIFY(hit(c, id).tip.contains(QStringLiteral("Not asked: the search was full")));
        QCOMPARE(c->hits().last().id, id);
    }

    void yourFiles()
    {
        MapCanvas *c = canvas("mapFiles");
        QCOMPARE(c->hits().size(), 1);
        QVERIFY2(c->hits().first().tip.contains(QStringLiteral("142 offered")), qPrintable(c->hits().first().tip));
        QVERIFY(c->hits().first().tip.contains(QStringLiteral("8 too large")));
        // thousands of files, and sizes down to nothing: no endless loop, no crash
        NetworkMap m = map();
        for (const qint64 n : {Q_INT64_C(1), Q_INT64_C(3000), Q_INT64_C(2000000000)}) {
            m.figures.insert(kOffered, n);
            m.figures.insert(kWaiting, n);
            for (const QSize s : {SS(300, 120), SS(80, 40), SS(9, 9)}) {
                c->resize(s);
                show(m);
                c->grab();
            }
        }
    }

    void hiddenAddresses()
    {
        page()->setAddressesHidden(true);
        const QRegularExpression address(QStringLiteral("\\d+\\.\\d+\\.\\d+\\.\\d+"));
        for (const char *n : {"mapServers", "mapFound", "mapFiles"})
            QVERIFY2(!tips(canvas(n)).contains(address), qPrintable(tips(canvas(n))));
        const ServerModel *m = tab()->model();
        for (int r = 0; r < m->rowCount(); ++r)
            for (int c = 0; c < m->columnCount(); ++c)
                QVERIFY2(!m->index(r, c).data().toString().contains(address), qPrintable(m->index(r, c).data().toString()));
        page()->setAddressesHidden(false);
        QVERIFY(tips(canvas("mapServers")).contains(address));
    }

    void nothingToShow()
    {
        NetworkMap m;
        show(m);
        for (const char *n : {"mapServers", "mapFound", "mapFiles"}) {
            QVERIFY2(!canvas(n)->message().isEmpty(), n);
            QVERIFY(canvas(n)->hits().isEmpty());
        }
        m = map();
        m.runs.clear();
        show(m);
        QVERIFY(canvas("mapServers")->message().isEmpty());
        QVERIFY(canvas("mapFound")->message().startsWith(QStringLiteral("Search for something")));
        // switched off: the frame's words stay
        m_app.core->network()->setEnabled(Net::ED2K, false);
        tab()->redraw();
        for (const char *n : {"mapServers", "mapFound", "mapFiles"}) QCOMPARE(canvas(n)->message(), QStringLiteral("eD2k is switched off."));
        m_app.core->network()->setEnabled(Net::ED2K, true);
        tab()->redraw();
        QVERIFY(!canvas("mapServers")->message().contains(QStringLiteral("switched off")));
    }

    void wildClaims()
    {
        NetworkMap m = map();
        for (const auto &v : {std::pair<qint64, int>{Q_INT64_C(4294967295), 3600000}, {1, 0}, {0, 1}}) {
            m.nodes[2].size = v.first;
            m.nodes[2].extra.insert(kUsers, v.first);
            m.nodes[2].answerMs = v.second;
            show(m);
            MapCanvas *c = canvas("mapServers");
            const QRectF a = hit(c, m.nodes.at(2).id).area;
            QVERIFY(QRectF(QPointF(0, 0), c->contentsRect().size()).contains(a));
            QVERIFY(a.width() <= S(46));
        }
    }

    void manyServers()
    {
        NetworkMap m = map();
        const MapNode one = m.nodes.at(3);
        for (int i = int(m.nodes.size()); i < kMapMaxNodes; ++i) {
            MapNode n = one;
            n.id = n.address = QStringLiteral("198.51.100.%1:%2").arg(i % 250).arg(4000 + i);
            n.name = QStringLiteral("server %1").arg(i);
            n.answerMs = i % 9 ? 20 + i % 700 : -1;
            n.state = i % 9 ? Answers : i % 2 ? NoAnswer : NotAsked;
            n.size = i * 977;
            n.extra.insert(kUsers, qint64(i) * 31);
            m.nodes << n;
        }
        MapCanvas *c = canvas("mapServers");
        show(m);
        QElapsedTimer t;
        t.start();
        QCOMPARE(c->hits().size(), kMapMaxNodes);
        const qint64 ms = t.elapsed();
        qInfo("2000 servers drawn in %lld ms", ms);
        QVERIFY2(ms < 300, qPrintable(QString::number(ms)));   // 30 ms on an idle machine; ten times that on a busy one
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapEd2k t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_ed2k.moc"

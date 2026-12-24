// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Gnutella" of the Networks page (docs/designs/network-maps/gnutella.md) with the demo core: the picture
// and the list belong together, places stay, hidden addresses, sentences instead of an empty picture, and how long a large
// search takes to draw.
#include <QtCore/QRegularExpression>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QPushButton>

#include "uib_helpers.h"
#include "mx/maps/gnutella_map.h"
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
namespace gm = mx::gnutmap;

class TstMapGnutella : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() const { return page()->tab(Net::Gnutella); }
    MapCanvas *canvas(const char *name) const { return tab()->findChild<MapCanvas *>(QLatin1String(name)); }
    NetworkMap map() const { return m_app.core->network()->networkMap(Net::Gnutella); }
    MapHistory history() const { return m_app.core->network()->mapHistory(Net::Gnutella); }
    // as the frame does it
    void show(const NetworkMap &m, const MapHistory &h) const
    {
        tab()->view()->showMessage(QString());
        tab()->view()->showMap(m, h);
    }
    static QRectF areaOf(MapCanvas *c, const QString &id)
    {
        for (const MapHit &h : c->hits()) if (h.id == id) return h.area;
        return {};
    }
    QString everyText() const
    {
        QStringList l;
        for (const char *n : {"gnutAnswers", "gnutMessages", "gnutTable"})
            for (const MapHit &h : canvas(n)->hits()) l << h.tip;
        const ServerModel *m = tab()->model();
        for (int r = 0; r < m->rowCount(); ++r)
            for (int c = 0; c < m->columnCount(); ++c) l << m->index(r, c).data().toString();
        for (const MapPane *p : tab()->findChildren<MapPane *>()) l << p->caption();
        return l.join(QLatin1Char('\n'));
    }
    QString cell(const QString &id, const QString &column) const
    {
        const ServerModel *m = tab()->model();
        for (int c = 0; c < m->columnCount(); ++c)
            if (m->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString() == column) return m->indexOf(id).siblingAtColumn(c).data().toString();
        return QStringLiteral("no such column");
    }

private slots:
    void initTestCase()
    {
        m_app.start(m_dir.path());
        m_app.mw->resize(SS(1024, 689));
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("gnutella")));
        QVERIFY(canvas("gnutAnswers") && canvas("gnutMessages") && canvas("gnutTable"));
    }

    void thePicture()
    {
        const NetworkMap m = map();
        int own = 0;
        for (const MapStep &s : m.runs.first().steps) own += s.extra.value(gm::xHops).toInt() == 0 ? 1 : 0;
        QVERIFY(own > 0);
        MapCanvas *c = canvas("gnutAnswers");
        int users = 0;
        QStringList ids;
        for (const MapHit &h : c->hits()) {
            QVERIFY(QRectF(c->contentsRect().translated(-c->contentsRect().topLeft())).contains(h.area));
            QVERIFY(!h.tip.isEmpty());
            h.id.isEmpty() ? void(++users) : void(ids << h.id);
        }
        QCOMPARE(users, m.runs.first().steps.size() - own + 1);          // and you
        QCOMPARE(ids.size(), m.nodes.size() + 1);                        // and the one that is gone
        for (const MapNode &n : m.nodes) QVERIFY(ids.contains(n.id));
        QCOMPARE(canvas("gnutMessages")->hits().size(), int(gm::Messages));
        QVERIFY(canvas("gnutMessages")->hits().first().tip.contains(QStringLiteral("In the last hour")));
        QCOMPARE(canvas("gnutTable")->hits().size(), 1);
        QVERIFY(canvas("gnutTable")->hits().first().tip.contains(QStringLiteral("Ultrapeers that have it: 2 of 2")));
        QVERIFY(everyText().contains(QStringLiteral("Who answered \"creative commons\": 74 user")));
    }

    void theList()
    {
        const NetworkMap m = map();
        for (const MapNode &n : m.nodes) QVERIFY(tab()->model()->indexOf(n.id).isValid());
        const QString first = m.nodes.first().id;
        QCOMPARE(cell(first, QStringLiteral("State")), QStringLiteral("Connected for 2 h 14 min"));
        QCOMPARE(cell(first, QStringLiteral("Ping")), QStringLiteral("38 ms"));
        QCOMPARE(cell(first, QStringLiteral("Link")), QStringLiteral("TLS, deflate"));
        QCOMPARE(cell(first, QStringLiteral("Search Table")), QStringLiteral("sent"));
        QCOMPARE(cell(first, QStringLiteral("Users Found")), QString::number(m.nodes.first().extra.value(gm::xFound).toInt()));
        const QString connecting = m.nodes.last().id;
        QCOMPARE(cell(connecting, QStringLiteral("State")), QStringLiteral("Connecting..."));
        QCOMPARE(cell(connecting, QStringLiteral("Received")), QString());
        // a remembered one is a row, not a dot
        const QString known = QStringLiteral("192.0.2.253:6346");
        QCOMPARE(cell(known, QStringLiteral("Program")), QStringLiteral("gtk-gnutella/1.2.2"));
        QVERIFY(areaOf(canvas("gnutAnswers"), known).isEmpty());
        // it has its own words in the header once it is connected
        QCOMPARE(tab()->view()->headerWords(m).simplified().remove(QLatin1Char(' ')), QStringLiteral("1412known"));
    }

    void clickInPictureAndList()
    {
        MapCanvas *c = canvas("gnutAnswers");
        const QString id = map().nodes.first().id;
        QTest::mouseClick(c, Qt::LeftButton, {}, (areaOf(c, id).center() + QPointF(c->contentsRect().topLeft())).toPoint());
        QCOMPARE(c->selected(), id);
        QCOMPARE(tab()->list()->selectedSourceRows().size(), 1);
        QCOMPARE(tab()->model()->rowAt(tab()->list()->selectedSourceRows().first()).id, id);
        const QString other = map().nodes.at(1).id;
        tab()->list()->selectRow(tab()->list()->mapFromSource(tab()->model()->indexOf(other)));
        QCOMPARE(c->selected(), other);
        QTest::mouseClick(c, Qt::LeftButton, {}, QPoint(S(6), S(6)));
        QVERIFY(tab()->list()->selectedSourceRows().isEmpty());
    }

    void placesStayWhenOthersComeAndGo()
    {
        MapCanvas *c = canvas("gnutAnswers");
        NetworkMap m = map();
        const QString id = m.nodes.at(1).id;
        const QRectF before = areaOf(c, id);
        MapNode n = m.nodes.first();
        for (int i = 0; i < 7; ++i) {
            n.id = n.address = QStringLiteral("203.0.113.%1:6346").arg(i + 100);
            m.nodes.prepend(n);
        }
        show(m, history());
        QCOMPARE(areaOf(c, id), before);
        for (const MapNode &a : std::as_const(m.nodes))
            for (const MapNode &b : std::as_const(m.nodes))
                if (a.id != b.id) QVERIFY2(!areaOf(c, a.id).intersects(areaOf(c, b.id)), qPrintable(a.id + QLatin1Char(' ') + b.id));
        m.nodes = {map().nodes.at(1)};
        show(m, history());
        QCOMPARE(areaOf(c, id), before);
        show(map(), history());
    }

    void hiddenAddresses()
    {
        static const QRegularExpression address(QStringLiteral("\\d+\\.\\d+\\.\\d+\\.\\d+"));
        const QString id = map().runs.first().steps.last().node;
        QVERIFY(everyText().contains(address));
        page()->setAddressesHidden(true);
        const QString all = everyText();
        QVERIFY2(!all.contains(address), qPrintable(address.match(all).captured()));
        QVERIFY(!all.contains(id));
        page()->setAddressesHidden(false);
        QVERIFY(everyText().contains(address));
    }

    void sentencesInsteadOfAPicture()
    {
        MapCanvas *c = canvas("gnutAnswers");
        NetworkMap m = map();
        m.runs.clear();
        show(m, history());                          // no search yet: the ultrapeers are there all the same
        QVERIFY(c->message().isEmpty());
        QCOMPARE(c->hits().size(), m.nodes.size() + 1);
        m.figures[gm::figSlotsUsed] = 0;
        m.nodes.clear();
        show(m, MapHistory());
        QVERIFY(!c->message().isEmpty());
        QVERIFY(!canvas("gnutMessages")->message().isEmpty());
        QVERIFY(canvas("gnutTable")->message().contains(QStringLiteral("no file is shared")));
        m = map();
        m.runs.first().steps.clear();
        show(m, history());
        QVERIFY(c->message().isEmpty() && !c->grab().isNull());
        // switched off: the frame's sentence stays
        m_app.core->network()->setEnabled(Net::Gnutella, false);
        tab()->redraw();
        for (const char *n : {"gnutAnswers", "gnutMessages", "gnutTable"}) QCOMPARE(canvas(n)->message(), QStringLiteral("Gnutella is switched off."));
        m_app.core->network()->setEnabled(Net::Gnutella, true);
        tab()->redraw();
        QVERIFY(c->message().isEmpty());
    }

    void pause()
    {
        auto *b = tab()->findChild<QPushButton *>(QStringLiteral("btnMapPause_gnutella"));
        QVERIFY(b && b->isVisible());
        canvas("gnutAnswers")->grab();                 // what is still to be drawn
        const int draws = canvas("gnutAnswers")->draws();
        b->click();
        emit m_app.core->network()->networkMapChanged(Net::Gnutella);
        canvas("gnutAnswers")->grab();
        QCOMPARE(canvas("gnutAnswers")->draws(), draws);
        b->click();
        canvas("gnutAnswers")->grab();
        QVERIFY(canvas("gnutAnswers")->draws() > draws);
    }

    void aLargeSearch()
    {
        NetworkMap m = map();
        MapRun &r = m.runs.first();
        const QList<MapStep> some = r.steps;
        r.steps.clear();
        for (int i = 0; i < kMapMaxSteps; ++i) {
            MapStep s = some.at(i % some.size());
            s.node = QString::number(i);
            s.results = i == 0 ? 2000000000 : s.results;      // a wild number makes no dot larger than the largest
            r.steps << s;
        }
        r.answered = 812;
        r.stepsLeftOut = 812 - kMapMaxSteps;
        show(m, history());
        MapCanvas *c = canvas("gnutAnswers");
        qint64 best = 1000000;
        for (int i = 0; i < 8; ++i) {
            c->refresh();
            QElapsedTimer t;
            t.start();
            c->hits();
            best = qMin(best, t.nsecsElapsed() / 1000);
        }
        QVERIFY2(best < 30000, qPrintable(QStringLiteral("%1 us").arg(best)));
        for (const MapHit &h : c->hits()) QVERIFY(h.area.width() <= S(12) + 1);
        QVERIFY(everyText().contains(QStringLiteral("500 shown")));
        show(map(), history());
    }

    void everySizeAndTheme()
    {
        Settings *s = m_app.core->settings();
        for (const char *theme : {"light", "dark"}) {
            s->setValue(QString(keys::ui::ColorTheme), QString::fromLatin1(theme));
            for (const QSize &size : {SS(1024, 689), SS(800, 600), SS(1600, 1000)}) {
                m_app.mw->resize(size);
                QVERIFY(!m_app.mw->grab().isNull());
                for (const char *n : {"gnutAnswers", "gnutMessages", "gnutTable"}) QVERIFY(!canvas(n)->hits().isEmpty());
                for (const MapPane *p : tab()->findChildren<MapPane *>()) QVERIFY2(p->legendFits(), qPrintable(p->caption()));
            }
        }
        m_app.mw->resize(SS(1024, 689));
    }

    void cleanupTestCase() { m_app.stop(); }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    // the picture is made of S(): every scale the program offers
    int failed = 0;
    for (const double scale : {1.0, 1.25, 1.5, 2.0}) {
        setUiScale(scale);
        installClassicLook(&app);
        TstMapGnutella each;
        failed += QTest::qExec(&each, argc, argv);
    }
    return failed;
}
#include "tst_map_gnutella.moc"

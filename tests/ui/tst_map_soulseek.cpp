// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Soulseek" of the Networks page with the demo core: the pictures and the list show the same things,
// clicks, Pause, Hide Addresses (names are IDs there), what is said when there is nothing to show, and how long drawing takes.
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QPushButton>

#include <limits>

#include "uib_helpers.h"
#include "mock/maps/demo_maps.h"
#include "mx/maps/soulseek_map.h"
#include "ui/kit/fit_check.h"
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
namespace sm = mx::slskmap;

class TstMapSoulseek : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() const { return page()->tab(Net::Soulseek); }
    NetworkService *net() const { return m_app.core->network(); }
    MapCanvas *canvas(const char *name) const { return tab()->findChild<MapCanvas *>(QLatin1String(name) + QStringLiteral("_soulseek")); }
    MapCanvas *answers() const { return canvas("mapAnswers"); }
    MapCanvas *tree() const { return canvas("mapTree"); }
    MapCanvas *searches() const { return canvas("mapSearches"); }
    static NetworkMap demo() { return mock::demoSoulseek().map(QDateTime::currentMSecsSinceEpoch()); }
    void show(NetworkMap m, const MapHistory &h = MapHistory())     // as the frame does
    {
        m.net = Net::Soulseek;
        m.taken = QDateTime::currentMSecsSinceEpoch();
        tab()->model()->setNodes(m.nodes);
        tab()->view()->showMessage(QString());
        tab()->view()->showMap(m, h);
    }
    QString everyText() const
    {
        QStringList l{tab()->stateText()};
        for (MapCanvas *c : {answers(), tree(), searches()})
            for (const MapHit &h : c->hits()) l << h.tip;
        const ServerModel *m = tab()->model();
        for (int r = 0; r < m->rowCount(); ++r)
            for (int c = 0; c < m->columnCount(); ++c) l << m->index(r, c).data().toString();
        for (MapPane *p : tab()->findChildren<MapPane *>()) l << p->caption();
        return l.join(QLatin1Char('\n'));
    }
    static QString tipsOf(MapCanvas *c)
    {
        QStringList l;
        for (const MapHit &h : c->hits()) l << h.tip;
        return l.join(QLatin1Char('\n'));
    }
    QString cell(const QString &id, int column) const { return tab()->model()->indexOf(id).siblingAtColumn(column).data().toString(); }
    static QPoint pointOf(MapCanvas *c, const QString &id)
    {
        for (const MapHit &h : c->hits())
            if (h.id == id) return (h.area.center() + c->contentsRect().topLeft()).toPoint();
        return {-1, -1};
    }

private slots:
    void initTestCase()
    {
        m_app.start(m_dir.path());
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("soulseek")));
        QVERIFY(answers() && tree() && searches());
    }
    void init()
    {
        page()->selectSubTab(QStringLiteral("overview"));               // the demo's map again
        page()->selectSubTab(QStringLiteral("soulseek"));
    }
    void cleanupTestCase() { m_app.stop(); }

    void theHeaderAndTheList()
    {
        // words the real plugin uses, then what the map adds
        QVERIFY2(tab()->stateText().startsWith(QStringLiteral("Logged in")), qPrintable(tab()->stateText()));
        QVERIFY(tab()->stateText().contains(QStringLiteral("187 file")));
        QVERIFY(tab()->stateText().contains(QStringLiteral("others can reach you")));
        const NetworkMap m = net()->networkMap(Net::Soulseek);
        QVERIFY(m.nodes.size() > 10);
        // the server of the list and the one of the map are one row, the first
        const QList<ServerEntry> servers = net()->servers(Net::Soulseek);
        QCOMPARE(servers.size(), 1);
        QCOMPARE(tab()->model()->rowCount(), int(m.nodes.size()));
        const NetRow first = tab()->model()->rows().first();
        QVERIFY(first.hasServer && first.hasNode);
        QCOMPARE(first.id, servers.first().id);
        QCOMPARE(cell(first.id, 1), QStringLiteral("Server"));
        for (const MapNode &n : m.nodes) {
            QVERIFY2(tab()->model()->indexOf(n.id).isValid(), qPrintable(n.id));
            QVERIFY2(!cell(n.id, 0).isEmpty() && !cell(n.id, 1).isEmpty() && !cell(n.id, 5).isEmpty(), qPrintable(n.id));
            if (n.kind == sm::Server) continue;
            if (n.kind == sm::Parent) {
                QCOMPARE(cell(n.id, 1), QStringLiteral("Search tree"));
                QVERIFY(cell(n.id, 5).endsWith(QStringLiteral("level 5")));
                QVERIFY(cell(n.id, 6).startsWith(QStringLiteral("22 ")));
            }
            if (n.state == sm::FileIn) QCOMPARE(cell(n.id, 5), QStringLiteral("sends you Rain on a tin roof.flac"));
            if (n.state == sm::Opening) QVERIFY(cell(n.id, 6).isEmpty());
            QCOMPARE(cell(n.id, 5).endsWith(QStringLiteral("name not checked")), n.extra.value(sm::extra::Claimed).toBool());
        }
    }

    void whoAnswered()
    {
        const NetworkMap m = net()->networkMap(Net::Soulseek);
        const MapRun run = m.runs.first();
        int dots = 0, linked = 0;
        for (const MapHit &h : answers()->hits()) {
            QVERIFY(QRectF(answers()->contentsRect()).translated(-answers()->contentsRect().topLeft()).contains(h.area));
            if (!h.tip.contains(QStringLiteral("Answered after"))) continue;
            ++dots;
            if (!h.id.isEmpty()) {
                ++linked;
                QVERIFY(tab()->model()->indexOf(h.id).isValid());
            }
        }
        QCOMPARE(dots, int(run.steps.size()));
        QCOMPARE(linked, 4);                                            // whose connection is still open
        const QString words = answers()->hits().first().tip;
        QVERIFY2(words.contains(QStringLiteral("118")) && words.endsWith(QStringLiteral("nothing that fits: 9")), qPrintable(words));
        QVERIFY(tipsOf(answers()).contains(QStringLiteral("Does not say its speed")));
        bool caption = false;
        for (MapPane *p : tab()->findChildren<MapPane *>()) caption |= p->caption().contains(QStringLiteral("\"field recordings\""));
        QVERIFY(caption);
    }

    // up: faster; across: later; the untold speeds are below all others; a wild claim stays in the picture
    void whereTheDotsAre()
    {
        NetworkMap m = demo();
        MapRun r;
        r.id = QStringLiteral("r");
        r.subject = QStringLiteral("x");
        r.started = 1000000;
        const auto add = [&r](const char *user, qint64 ms, qint64 speed, int files, int state) {
            MapStep s;
            s.node = QString::fromLatin1(user);
            s.answered = r.started + ms;
            s.results = files;
            s.state = state;
            s.extra = {{QString(sm::answer::Speed), speed}, {QString(sm::answer::Waiting), 3}};
            r.steps << s;
        };
        add("slow", 1000, 20 * 1024, 1, sm::FreeSlot);
        add("fast", 9000, 5 << 20, 1, sm::LongQueue);
        add("untold", 5000, 0, 1, sm::ShortQueue);
        add("wild", 24000, std::numeric_limits<qint64>::max(), std::numeric_limits<int>::max(), sm::ShortQueue);
        r.answered = 4;
        r.stepsLeftOut = 7;
        m.runs = {r};
        show(m);
        const auto at = [&](const char *user) {
            for (const MapHit &h : answers()->hits()) if (h.tip.startsWith(QLatin1String(user))) return h.area;
            return QRectF();
        };
        QVERIFY(at("slow").center().y() > at("fast").center().y());
        QVERIFY(at("untold").center().y() > at("slow").center().y());
        QVERIFY(at("slow").center().x() < at("untold").center().x() && at("untold").center().x() < at("fast").center().x());
        QVERIFY(at("wild").width() <= S(20) && QRectF(QPointF(), QSizeF(answers()->contentsRect().size())).contains(at("wild")));
        QVERIFY(tipsOf(answers()).contains(QStringLiteral("not in the picture: 7")));   // the list was full
        const QRectF before = at("slow");
        show(m);
        QCOMPARE(at("slow"), before);                                   // a dot stays where it is
    }

    void clicks()
    {
        const NetworkMap m = net()->networkMap(Net::Soulseek);
        for (const MapNode &n : m.nodes) {
            if (n.kind == sm::Connection) continue;                     // the tree: server, parent, top
            const QPoint at = pointOf(tree(), n.id);
            QVERIFY2(at.x() >= 0, qPrintable(n.id));
            QTest::mouseClick(tree(), Qt::LeftButton, {}, at);
            const QModelIndexList rows = tab()->list()->selectedSourceRows();
            QCOMPARE(rows.size(), 1);
            QCOMPARE(tab()->model()->rowAt(rows.first()).id, n.id);
            QCOMPARE(tree()->selected(), n.id);
        }
        // a row marks its dot in the picture of the answers
        QString user;
        for (const MapHit &h : answers()->hits()) if (!h.id.isEmpty()) user = h.id;
        tab()->selectNode(user);
        QCOMPARE(answers()->selected(), user);
        // the menu of the server's dot is that of its row
        uib::armMenu();
        const QPoint at = pointOf(tree(), net()->servers(Net::Soulseek).first().id);
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, tree()->mapToGlobal(at));
        QCoreApplication::sendEvent(tree(), &e);
        QMenu *menu = uib::waitMenu("the server's dot");
        QVERIFY(menu);
        QVERIFY(uib::menuAction(menu, QStringLiteral("Disconnect")) && uib::menuAction(menu, QStringLiteral("Disconnect"))->isEnabled());
        QVERIFY(uib::menuAction(menu, QStringLiteral("View Server Messages")));
        uib::closeMenus();
    }

    void theTree()
    {
        NetworkMap m = demo();
        QVERIFY(tipsOf(tree()).contains(QStringLiteral("not known to us")));
        // 100000 levels: a claim of others, no reason to draw them all
        m.figures[sm::figure::Level] = 100001;
        show(m);
        QVERIFY(tree()->hits().size() < 60);
        QVERIFY(tipsOf(tree()).contains(QStringLiteral("quietriver")) && tipsOf(tree()).contains(QStringLiteral("tapehead")));
        // the parent is the top itself
        QList<MapNode> nodes;
        for (const MapNode &n : std::as_const(m.nodes)) if (n.kind != sm::BranchTop) nodes << n;
        m.nodes = nodes;
        m.figures[sm::figure::Level] = 1;
        show(m);
        QVERIFY(!tipsOf(tree()).contains(QStringLiteral("not known to us")));
        // no parent: the picture says who sends the searches, or that nobody does
        nodes.clear();
        for (const MapNode &n : std::as_const(m.nodes)) if (n.kind != sm::Parent) nodes << n;
        m.nodes = nodes;
        m.figures.remove(sm::figure::Level);
        const QList<QPair<int, QString>> says{{sm::FromServer, QStringLiteral("the server sends you the searches")},
                                              {sm::Nobody, QStringLiteral("nobody finds your files")},
                                              {sm::NotAsked, QStringLiteral("You share no files")}};
        for (const auto &s : says) {
            m.figures[sm::figure::SearchSource] = s.first;
            show(m);
            QVERIFY2(tipsOf(tree()).contains(s.second), qPrintable(tipsOf(tree())));
        }
        MapNode c;
        c.id = QStringLiteral("link-99");
        c.kind = sm::Connection;
        c.state = sm::Candidate;
        m.nodes << c;
        show(m);
        QVERIFY(tipsOf(tree()).contains(QStringLiteral("being tried: 1")));
        QCOMPARE(cell(c.id, 0), QStringLiteral("not known yet"));
    }

    void nothingToShow()
    {
        show(NetworkMap());                                             // not logged in
        QCOMPARE(answers()->message(), QStringLiteral("Search for something: the map shows who answers."));
        QCOMPARE(tree()->message(), QStringLiteral("Not logged in to Soulseek"));
        for (MapCanvas *c : {answers(), tree(), searches()}) QVERIFY(!c->grab().isNull());
        net()->setEnabled(Net::Soulseek, false);
        page()->selectSubTab(QStringLiteral("overview"));
        page()->selectSubTab(QStringLiteral("soulseek"));
        for (MapCanvas *c : {answers(), tree(), searches()}) QCOMPARE(c->message(), QStringLiteral("Soulseek is switched off."));
        net()->setEnabled(Net::Soulseek, true);
        net()->connectNetwork(Net::Soulseek);
        page()->selectSubTab(QStringLiteral("overview"));
        page()->selectSubTab(QStringLiteral("soulseek"));
        QVERIFY(answers()->message().isEmpty() && tree()->message().isEmpty());
    }

    // names are the IDs of Soulseek: neither they nor addresses are left in any text
    void hiddenAddresses()
    {
        const NetworkMap m = net()->networkMap(Net::Soulseek);
        QStringList secret{m.figures.value(sm::figure::UserName).toString()};
        for (const MapNode &n : m.nodes) secret << n.name << n.address;
        for (const MapStep &s : m.runs.first().steps) secret << s.node;
        secret.removeAll(QString());
        QVERIFY(secret.size() > 100);
        const QString open = everyText();
        for (const QString &s : std::as_const(secret)) QVERIFY2(open.contains(s), qPrintable(s));
        page()->setAddressesHidden(true);
        const QString hidden = everyText();
        page()->setAddressesHidden(false);
        for (const QString &s : std::as_const(secret)) QVERIFY2(!hidden.contains(s), qPrintable(s));
        QVERIFY(hidden.contains(QStringLiteral("hidden")));
    }

    void pause()
    {
        auto *b = tab()->findChild<QPushButton *>(QStringLiteral("btnMapPause_soulseek"));
        QVERIFY(b && !b->isHidden());
        b->click();
        QVERIFY(net()->networkMap(Net::Soulseek).nodes.isEmpty());      // nobody watches
        QVERIFY(!answers()->hits().isEmpty());                          // the picture stays
        b->click();
        QVERIFY(!net()->networkMap(Net::Soulseek).nodes.isEmpty());
    }

    void sizesAndScales()
    {
        const double was = uiScale();
        for (const double f : {1.0, 1.25, 1.5, 2.0}) {
            setUiScale(f);
            NetworksPage p(m_app.core, m_app.mw);
            p.resize(SS(1000, 600));
            p.show();
            p.selectSubTab(QStringLiteral("soulseek"));
            NetworkTab *t = p.tab(Net::Soulseek);
            QVERIFY(t->panes());
            for (const QSize &s : {SS(1000, 600), SS(780, 480), SS(400, 200)}) {
                p.resize(s);
                QCoreApplication::processEvents();
                for (MapCanvas *c : t->findChildren<MapCanvas *>()) {
                    const QRectF in(QPointF(), QSizeF(c->contentsRect().size()));
                    for (const MapHit &h : c->hits())
                        QVERIFY2(s.width() < SS(780, 0).width() || in.adjusted(-1, -1, 1, 1).contains(h.area),
                                 qPrintable(c->objectName() + QLatin1Char(' ') + h.tip));
                    QVERIFY(!c->grab().isNull());
                }
                if (s != SS(1000, 600)) continue;
                for (MapPane *pane : t->findChildren<MapPane *>()) QVERIFY2(pane->legendFits(), qPrintable(pane->caption()));
            }
        }
        setUiScale(was);
    }

    void aFullMapIsDrawnQuickly()
    {
        NetworkMap m = demo();
        MapRun &r = m.runs.first();
        while (r.steps.size() < kMapMaxSteps) {
            MapStep s = r.steps.at(r.steps.size() % 100);
            s.node = QStringLiteral("user%1").arg(r.steps.size());
            r.steps << s;
        }
        while (m.nodes.size() < kMapMaxNodes) {
            MapNode n = m.nodes.last();
            n.id = QStringLiteral("many-%1").arg(m.nodes.size());
            n.name = QStringLiteral("user%1").arg(m.nodes.size());
            m.nodes << n;
        }
        show(m);
        double best = 1e9;
        for (int i = 0; i < 10; ++i) {
            QElapsedTimer t;
            for (MapCanvas *c : {answers(), tree(), searches()}) c->refresh();
            t.start();
            for (MapCanvas *c : {answers(), tree(), searches()}) c->hits();
            best = qMin(best, double(t.nsecsElapsed()) / 1e6);
        }
        qInfo("drawn in %.1f ms", best);
        QVERIFY2(best < 30, qPrintable(QString::number(best)));
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapSoulseek t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_soulseek.moc"

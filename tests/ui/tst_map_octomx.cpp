// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab of the OctoMX network with the demo core (docs/designs/network-maps/octomx.md): picture and list belong
// together, the entries of a user, the rooms, hidden addresses, Pause, what stands there without a map, every scale and
// theme, and a picture of 2 000 users.
#include <QtCore/QCryptographicHash>
#include <QtCore/QRegularExpression>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>

#include <algorithm>
#include <cmath>

#include "uib_helpers.h"
#include "mx/maps/octomx_map.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_manager.h"
#include "ui/pages/chat_page.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/maps/network_view.h"
#include "ui/pages/networks/network_tab.h"
#include "ui/pages/networks_page.h"

using namespace mx;
using namespace mx::ui;
namespace om = mx::octomxmap;

class TstMapOctomx : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    int m_profile = 0;

    NetworksPage *page() const { return qobject_cast<NetworksPage *>(m_app.mw->page(QStringLiteral("networks"))); }
    NetworkTab *tab() const { return page()->tab(Net::Overlay); }
    MapCanvas *canvas(const char *name) const { return tab()->findChild<MapCanvas *>(QLatin1String(name)); }
    MapCanvas *users() const { return canvas("octomxUsers"); }
    MapCanvas *messages() const { return canvas("octomxMessages"); }
    MapCanvas *rooms() const { return canvas("octomxRooms"); }
    NetworkMap map() const { return m_app.core->network()->networkMap(Net::Overlay); }
    MapHistory history() const { return m_app.core->network()->mapHistory(Net::Overlay); }
    void open()
    {
        m_app.start(m_dir.filePath(QString::number(++m_profile)));
        m_app.mw->showPage(QStringLiteral("networks"));
        QVERIFY(page()->selectSubTab(QStringLiteral("octomx")));
        QVERIFY(users() && messages() && rooms());
    }
    static const MapNode *find(const NetworkMap &m, const QString &name)
    {
        for (const MapNode &n : m.nodes)
            if (n.name == name) return &n;
        return nullptr;
    }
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
    static NetworkMap bigMap(int n)
    {
        NetworkMap m;
        m.net = Net::Overlay;
        m.taken = 1000000000;
        m.figures = {{QLatin1String(om::kYou), QStringLiteral("me_00000")}, {QLatin1String(om::kFiles), 3}, {QLatin1String(om::kHidden), false}};
        for (int i = 0; i < n; ++i) {
            MapNode u;
            const QByteArray hash = QCryptographicHash::hash(QByteArray::number(i), QCryptographicHash::Sha256);
            u.id = QStringLiteral("user:") + QString::fromLatin1(hash.toHex());
            u.kind = om::User;
            u.state = i < 50 ? om::Linked : om::Known;
            u.name = QStringLiteral("somebody_%1").arg(i, 5, 10, QLatin1Char('0'));
            u.size = i == 0 ? Q_INT64_C(9000000000000000000) : i;   // a wild claim
            u.place = hash.left(8);
            u.heard = m.taken - i;
            if (i >= 50) u.via = m.nodes.at(i % 50).id;
            m.nodes << u;
        }
        return m;
    }

private slots:
    void init() { open(); }
    void cleanup() { m_app.stop(); }

    void everyUserIsADotAndARow()
    {
        const NetworkMap m = map();
        QVERIFY(m.nodes.size() > 40);
        int people = 0;
        for (const MapNode &n : m.nodes) {
            const bool row = tab()->model()->indexOf(n.id).isValid();
            QCOMPARE(row, n.kind != om::Room);
            if (n.kind == om::Room) continue;
            ++people;
            const MapHit h = hitOf(users(), n.id);
            QCOMPARE(h.id, n.id);
            QVERIFY(QRectF(QPointF(0, 0), QSizeF(users()->contentsRect().size())).contains(h.area));
            QVERIFY2(n.name.isEmpty() || h.tip.startsWith(n.name), qPrintable(h.tip));
        }
        QCOMPARE(users()->hits().size(), people + 1);   // and you
        // inside the line only links, outside it only the others
        const QRectF r(QPointF(0, 0), QSizeF(users()->contentsRect().size()));
        for (const MapNode &n : m.nodes) {
            if (n.kind == om::Room) continue;
            const QPointF at = hitOf(users(), n.id).area.center() - QRectF(users()->contentsRect().translated(-users()->contentsRect().topLeft())).center();
            const double far = std::hypot(at.x() / (r.width() * 0.29), at.y() / (r.height() * 0.37));
            QVERIFY2(n.state == om::Known ? far > 1.0 : far < 1.0, qPrintable(n.name));
        }
        // the bootstrap peer that is not linked is a row and no dot
        const QString boot = QStringLiteral("198.51.100.240:6699");
        QVERIFY(tab()->model()->indexOf(boot).isValid());
        QVERIFY(hitOf(users(), boot).id.isEmpty());
        QCOMPARE(cell(boot, "State"), QStringLiteral("Not connected"));
        QVERIFY(tab()->stateText().contains(QStringLiteral("links opened by others")));
    }

    void whatTheListSays()
    {
        const NetworkMap m = map();
        const MapNode *in = find(m, QStringLiteral("marmotwanderer_20391")), *out = find(m, QStringLiteral("mapleleaf_12018")),
                      *relay = find(m, QStringLiteral("driftwood_59762")), *known = find(m, QStringLiteral("helping_holly_88120"));
        QVERIFY(in && out && relay && known);
        QCOMPARE(cell(in->id, "Opened"), QStringLiteral("they called"));
        QCOMPARE(cell(in->id, "List"), QStringLiteral("Hotlist"));
        QCOMPARE(cell(in->id, "Link"), QStringLiteral("TCP"));
        QCOMPARE(cell(out->id, "Opened"), QStringLiteral("you called"));
        QCOMPARE(cell(out->id, "Link"), QStringLiteral("UDP"));
        QCOMPARE(cell(relay->id, "Link"), QStringLiteral("relayed"));
        QCOMPARE(relay->via, find(m, QStringLiteral("sundial_44120"))->id);
        QCOMPARE(cell(relay->id, "Address"), QStringLiteral("through sundial_44120"));
        QVERIFY(hitOf(users(), relay->id).tip.contains(QStringLiteral("Linked to you through sundial_44120 (relayed)")));
        QCOMPARE(cell(known->id, "State"), QStringLiteral("Through others"));
        QCOMPARE(cell(known->id, "Opened"), QString());
        QCOMPARE(cell(known->id, "Files"), QStringLiteral("412"));
        QVERIFY(cell(in->id, "Last heard").endsWith(QStringLiteral("ago")));
        QVERIFY(hitOf(users(), known->id).tip.contains(QStringLiteral("as the user says")));
        // through whom somebody was heard, in the words of the tool tip; not known: not said
        int said = 0, open = 0;
        for (const MapNode &n : m.nodes) {
            if (n.state != om::Known || n.kind != om::User) continue;
            const QString tip = hitOf(users(), n.id).tip;
            QCOMPARE(tip.contains(QStringLiteral("Last heard through ")), !n.via.isEmpty());
            ++(n.via.isEmpty() ? open : said);
            for (const MapNode &v : m.nodes)
                if (v.id == n.via) QVERIFY2(tip.contains(QStringLiteral("Last heard through %1, ").arg(v.name)), qPrintable(tip));
        }
        QVERIFY(said > 0 && open > 0);
    }

    // the lines themselves: a relayed link goes by way of who carries it, a dotted line leads to who was heard through a link
    void linesThroughOthers()
    {
        auto at = [](const char *id, int state, const char *place) {
            MapNode n;
            n.id = QLatin1String(id);
            n.kind = om::User;
            n.state = state;
            n.size = 1;
            n.place = QByteArray::fromHex(place);
            return n;
        };
        NetworkMap m = bigMap(0);
        m.nodes = {at("carrier", om::Linked, "00000000ffffffff"), at("far", om::Linked, "40000000ffffffff"), at("other", om::Known, "c000000080000000")};
        m.nodes[1].transport = QStringLiteral("relay");
        // how much of the way between two dots is drawn on, without the ends
        auto drawn = [&](const QString &from, const QString &to) {
            const QImage img = users()->grab().toImage();
            const double dpr = img.devicePixelRatio();
            const QPointF o = users()->contentsRect().topLeft();
            auto spot = [&](const QString &id) { return id.isEmpty() ? QRectF(QPointF(0, 0), QSizeF(users()->contentsRect().size())).center() : hitOf(users(), id).area.center(); };
            const QPointF a = spot(from), b = spot(to);
            const QRgb ground = color(keys::colors::GraphBackground).rgb();
            int hit = 0;
            for (int i = 0; i < 100; ++i) {
                const QPoint c = ((o + a + (b - a) * (0.2 + 0.6 * i / 100.0)) * dpr).toPoint();
                bool any = false;
                for (int x = -1; x <= 1; ++x)
                    for (int y = -1; y <= 1; ++y) any = any || (img.pixel(c + QPoint(x, y)) & 0xffffff) != (ground & 0xffffff);
                hit += any ? 1 : 0;
            }
            return hit;
        };
        const QString you, carrier = QStringLiteral("carrier"), far = QStringLiteral("far"), other = QStringLiteral("other");
        tab()->view()->showMap(m, MapHistory());     // not known through whom: as before
        QVERIFY2(drawn(you, far) > 80, qPrintable(QString::number(drawn(you, far))));
        QVERIFY(drawn(carrier, far) < 20 && drawn(carrier, other) < 20);
        m.nodes[1].via = m.nodes[2].via = carrier;
        tab()->view()->showMap(m, MapHistory());
        QVERIFY2(drawn(carrier, far) > 80 && drawn(carrier, other) > 60, qPrintable(QStringLiteral("%1 %2").arg(drawn(carrier, far)).arg(drawn(carrier, other))));
        QVERIFY(drawn(you, far) < 20);
        QVERIFY(drawn(you, carrier) > 80);           // the first half of the way
        QVERIFY(drawn(you, other) < 20);             // no link of yours
        // one that is not in the picture (it closed): as if it were not known
        m.nodes[1].via = m.nodes[2].via = QStringLiteral("gone");
        tab()->view()->showMap(m, MapHistory());
        QVERIFY(drawn(you, far) > 80 && drawn(carrier, other) < 20);
        // very many: only for the Hotlist
        m.nodes[1].via.clear();
        m.nodes[2].via = carrier;
        for (int i = 0; i < 100; ++i) {
            MapNode n = m.nodes.at(2);
            n.id += QString::number(i);
            m.nodes << n;
        }
        tab()->view()->showMap(m, MapHistory());
        QVERIFY(drawn(carrier, other) < 20);
        m.nodes[2].extra.insert(QLatin1String(om::kHotlist), true);
        tab()->view()->showMap(m, MapHistory());
        QVERIFY(drawn(carrier, other) > 60);
    }

    // who is reached or heard through somebody stands beside them: no line between the two runs through the middle
    void besideWhoTheyComeThrough()
    {
        const NetworkMap m = map();
        const QSizeF size(users()->contentsRect().size());
        auto at = [&](const QString &id) {           // in units of the dotted line
            const QPointF d = hitOf(users(), id).area.center() - QRectF(QPointF(0, 0), size).center();
            return QPointF(d.x() / (size.width() * 0.29), d.y() / (size.height() * 0.37));
        };
        int lines = 0;
        for (const MapNode &n : m.nodes) {
            if (n.via.isEmpty()) continue;
            ++lines;
            const QPointF a = at(n.via), b = at(n.id);
            const double cosine = QPointF::dotProduct(a, b) / std::hypot(a.x(), a.y()) / std::hypot(b.x(), b.y());
            // 45 degrees, and up to 8 more as the room outside the line is wider than it is high
            QVERIFY2(cosine > std::cos(55 * M_PI / 180), qPrintable(n.name));
            double nearest = 10;
            for (int i = 0; i <= 50; ++i) nearest = qMin(nearest, std::hypot(a.x() + (b.x() - a.x()) * i / 50, a.y() + (b.y() - a.y()) * i / 50));
            QVERIFY2(nearest > 0.4, qPrintable(QStringLiteral("%1: %2").arg(n.name).arg(nearest)));
            QVERIFY2(!hitOf(users(), n.via).area.contains(hitOf(users(), n.id).area.center()), qPrintable(n.name));   // not on top of each other
        }
        QVERIFY(lines > 20);
    }

    void pictureAndListBelongTogether()
    {
        const QString id = find(map(), QStringLiteral("pixelcat_00030"))->id;
        const QPointF at = hitOf(users(), id).area.center() + QPointF(users()->contentsRect().topLeft());
        const int draws = users()->draws();
        QTest::mouseClick(users(), Qt::LeftButton, {}, at.toPoint());
        QCOMPARE(tab()->list()->selectedSourceRows().size(), 1);
        QCOMPARE(tab()->model()->rowAt(tab()->list()->selectedSourceRows().first()).id, id);
        const QString other = find(map(), QStringLiteral("helping_holly_88120"))->id;
        tab()->list()->selectRow(tab()->list()->mapFromSource(tab()->model()->indexOf(other)));
        QCOMPARE(users()->selected(), other);
        users()->grab();
        QCOMPARE(users()->draws(), draws);
    }

    void theEntriesOfAUser()
    {
        const NetworkMap m = map();
        auto entry = [](QMenu *menu, const char *text) -> QAction * {
            for (QAction *a : menu->actions())
                if (a->text().remove(QLatin1Char('&')) == QLatin1String(text)) return a;
            return nullptr;
        };
        auto menuOf = [&](const QString &id) {
            uib::armMenu();
            tab()->showNodeMenu(id, m_app.mw->mapToGlobal(QPoint(50, 50)));
            return uib::waitMenu("octomx");
        };
        const MapNode *link = find(m, QStringLiteral("mapleleaf_12018"));
        QMenu *menu = menuOf(link->id);
        QVERIFY(menu);
        for (const char *t : {"Browse", "Send Message", "Whois", "Add To Hotlist", "Ignore", "Disconnect"})
            QVERIFY2(entry(menu, t) && entry(menu, t)->isEnabled(), t);
        QVERIFY(!entry(menu, "Connect")->isEnabled());       // linked already
        for (QAction *a : menu->actions())                    // every entry says what it acts on (kit/selection_menu.h)
            QVERIFY2(a->isSeparator() || a->property(selmenu::kTargets).isValid() || a->property(selmenu::kOneRow).isValid() || a->property(selmenu::kNotRows).isValid(), qPrintable(a->text()));
        const int before = m_app.core->users()->hotlist().size();
        entry(menu, "Add To Hotlist")->trigger();
        QCOMPARE(m_app.core->users()->hotlist().size(), before + 1);
        entry(menu, "Ignore")->trigger();
        QVERIFY(std::any_of(m_app.core->users()->ignored().cbegin(), m_app.core->users()->ignored().cend(), [&](const UserRef &u) { return u.name == link->name; }));
        menu->close();
        QTRY_VERIFY(!uib::openMenu());
        // a user known through others: no link to close. A bootstrap peer: Connect, and nothing of a user
        menu = menuOf(find(m, QStringLiteral("helping_holly_88120"))->id);
        QVERIFY(menu && entry(menu, "Browse")->isEnabled() && !entry(menu, "Disconnect")->isEnabled());
        menu->close();
        QTRY_VERIFY(!uib::openMenu());
        menu = menuOf(QStringLiteral("198.51.100.240:6699"));
        QVERIFY(menu && entry(menu, "Connect")->isEnabled() && entry(menu, "Remove")->isEnabled());
        for (const char *t : {"Browse", "Send Message", "Whois", "Add To Hotlist", "Ignore"}) QVERIFY2(!entry(menu, t)->isEnabled(), t);
        menu->close();
        QTRY_VERIFY(!uib::openMenu());
        // several rows: what works on one is gray, the rest acts on all of them
        tab()->list()->selectAll();
        uib::armMenu();
        tab()->showMenu(tab()->list()->mapFromSource(tab()->model()->indexOf(link->id)), m_app.mw->mapToGlobal(QPoint(50, 50)));
        menu = uib::waitMenu("octomx, all rows");
        QVERIFY(menu && !entry(menu, "Browse")->isEnabled() && entry(menu, "Add To Hotlist")->isEnabled());
        QVERIFY(entry(menu, "Add To Hotlist")->property(selmenu::kTargets).toStringList().size() > 40);
        menu->close();
        QTRY_VERIFY(!uib::openMenu());
    }

    void roomsAreJoinedByADoubleClick()
    {
        const NetworkMap m = map();
        QVERIFY(!rooms()->hits().isEmpty());
        const MapNode *room = nullptr;
        for (const MapHit &h : rooms()->hits())
            for (const MapNode &n : m.nodes)
                if (!room && n.id == h.id && n.state == om::NotJoined) room = &n;
        QVERIFY(room);
        QVERIFY(hitOf(rooms(), room->id).tip.contains(QStringLiteral("Double click")));
        const int joined = m_app.core->chat()->joinedRooms().size();
        const QPoint at = (hitOf(rooms(), room->id).area.center() + QPointF(rooms()->contentsRect().topLeft())).toPoint();
        QTest::mouseClick(rooms(), Qt::LeftButton, {}, at);
        QVERIFY(tab()->list()->selectedSourceRows().isEmpty());        // a room is no row
        QTest::mouseDClick(rooms(), Qt::LeftButton, {}, at);
        QCOMPARE(m_app.core->chat()->joinedRooms().size(), joined + 1);
        QVERIFY(m_app.core->chat()->joinedRooms().last().name.startsWith(room->name));
        QVERIFY(m_app.mw->page(QStringLiteral("chat")) && !m_app.mw->page(QStringLiteral("chat"))->isVisible());   // the map stays
        // a room you are in is shown on the Chat page
        const MapNode *in = nullptr;
        for (const MapNode &n : m.nodes)
            if (n.kind == om::Room && n.state == om::Joined && !hitOf(rooms(), n.id).id.isEmpty()) in = &n;
        QVERIFY(in);
        QTest::mouseDClick(rooms(), Qt::LeftButton, {}, (hitOf(rooms(), in->id).area.center() + QPointF(rooms()->contentsRect().topLeft())).toPoint());
        auto *chat = qobject_cast<ChatPage *>(m_app.mw->page(QStringLiteral("chat")));
        QVERIFY(chat && chat->isVisible() && chat->currentRoom());
        QVERIFY(chat->currentRoom()->room().name.startsWith(in->name));   // the demo adds "_<hash>"
    }

    void messagesPerMinute()
    {
        QCOMPARE(messages()->hits().size(), int(om::MessageKinds));
        for (const MapHit &h : messages()->hits()) {
            QVERIFY(h.id.isEmpty());
            QVERIFY2(h.tip.contains(QStringLiteral("Last 5 minutes:")) && h.tip.contains(QStringLiteral("Last hour:")), qPrintable(h.tip));
        }
        // the numbers: 30 steps of 10 seconds are the last 5 minutes; a gap is not counted
        NetworkMap m = bigMap(1);
        MapHistory h;
        QList<qint64> v(360, 1);
        for (int i = 350; i < 360; ++i) v[i] = -1;
        h.values.insert(om::counterName(om::Presence, false, false), v);
        h.values.insert(om::counterName(om::Presence, false, true), QList<qint64>(360, 7));   // the hidden identity's
        tab()->view()->showMap(m, h);
        QVERIFY2(messages()->hits().first().tip.contains(QStringLiteral("Last 5 minutes: 20 received, 0 sent")), qPrintable(messages()->hits().first().tip));
        QVERIFY(messages()->hits().first().tip.contains(QStringLiteral("Last hour: 350 received, 0 sent")));
        // hidden over I2P: no searches, no hash links, and only its own numbers
        m.figures.insert(QLatin1String(om::kHidden), true);
        tab()->view()->showMap(m, h);
        QCOMPARE(messages()->hits().size(), 4);
        QVERIFY(messages()->hits().first().tip.contains(QStringLiteral("Last 5 minutes: 210 received")));
        for (const MapHit &x : messages()->hits()) QVERIFY(!x.tip.startsWith(QStringLiteral("Searches")) && !x.tip.startsWith(QStringLiteral("Hash links")));
    }

    void hiddenAddresses()
    {
        const QRegularExpression address(QStringLiteral("\\d+\\.\\d+\\.\\d+\\.\\d+|:\\d{4,5}|[0-9a-f]{16}"));
        auto shown = [&] {
            QStringList l;
            for (MapCanvas *c : {users(), messages(), rooms()})
                for (const MapHit &h : c->hits()) l << h.tip;
            const ServerModel *m = tab()->model();
            for (int r = 0; r < m->rowCount(); ++r)
                for (int c = 0; c < m->columnCount(); ++c) l << m->index(r, c).data().toString();
            return l.filter(address);
        };
        QVERIFY(!shown().isEmpty());
        page()->setAddressesHidden(true);
        const QStringList left = shown();
        page()->setAddressesHidden(false);
        QVERIFY2(left.isEmpty(), qPrintable(left.join(QLatin1Char('\n'))));
        QVERIFY(!shown().isEmpty());
    }

    void pauseKeepsThePicture()
    {
        auto *pause = tab()->findChild<QPushButton *>(QStringLiteral("btnMapPause_octomx"));
        QVERIFY(pause && !pause->isHidden());
        const int hits = int(users()->hits().size());
        pause->click();
        emit m_app.core->network()->networkMapChanged(Net::Overlay);
        QCOMPARE(users()->hits().size(), hits);
        pause->click();
        QCOMPARE(users()->hits().size(), hits);
    }

    void withoutAMap()
    {
        // switched off
        m_app.core->network()->setEnabled(Net::Overlay, false);
        emit m_app.core->network()->networkMapChanged(Net::Overlay);
        for (MapCanvas *c : {users(), messages(), rooms()}) QCOMPARE(c->message(), QStringLiteral("OctoMX is switched off."));
        m_app.core->network()->setEnabled(Net::Overlay, true);
        // switched on and not running: the network's own words, never an empty black box
        tab()->view()->showMessage(QString());
        tab()->view()->showMap(NetworkMap(), MapHistory());
        for (MapCanvas *c : {users(), messages(), rooms()}) QVERIFY(!c->message().isEmpty());
        // running and alone: you, and a sentence
        tab()->view()->showMessage(QString());
        tab()->view()->showMap(bigMap(0), MapHistory());
        QVERIFY(users()->message().isEmpty());
        QCOMPARE(users()->hits().size(), 1);
        QVERIFY(tab()->view()->headerWords(bigMap(0)).isEmpty());
    }

    void twoThousandUsers()
    {
        const NetworkMap m = bigMap(kMapMaxNodes);
        tab()->view()->showMap(m, history());
        users()->hits();
        qint64 best = 1000;
        for (int i = 0; i < 5; ++i) {
            users()->refresh();
            QElapsedTimer t;
            t.start();
            users()->hits();
            best = qMin(best, t.elapsed());
        }
        qInfo("2 000 users drawn in %lld ms", best);
        QVERIFY2(best <= 60, qPrintable(QString::number(best)));   // 30 ms are wanted; twice that on a busy machine
        QCOMPARE(users()->hits().size(), kMapMaxNodes + 1);
        double largest = 0;
        for (const MapHit &h : users()->hits()) largest = qMax(largest, h.area.width());
        QVERIFY(largest <= S(16) + 1);
        // a dot stays where it is when others come and go
        const QRectF was = hitOf(users(), m.nodes.at(700).id).area;
        NetworkMap fewer = m;
        fewer.nodes = {m.nodes.at(0), m.nodes.at(700), m.nodes.at(900)};
        fewer.nodes[1].state = om::Known;
        tab()->view()->showMap(fewer, history());
        QCOMPARE(hitOf(users(), m.nodes.at(700).id).area.center(), was.center());
    }

    void everyScaleAndTheme()
    {
        m_app.stop();
        for (const double scale : {1.0, 1.25, 1.5, 2.0}) {
            setUiScale(scale);
            installClassicLook(qApp);
            open();
            m_app.mw->resize(S(1024), S(689));
            QTest::qWait(20);
            for (const char *theme : {"classic", "classic-light", "modern-dark", "modern-light"}) {
                m_app.core->settings()->setValue(QString(keys::ui::Theme), QString::fromLatin1(theme));
                QTest::qWait(20);
                for (MapPane *p : tab()->findChildren<MapPane *>()) {
                    QVERIFY2(p->legendFits(), qPrintable(QStringLiteral("%1 at %2: %3").arg(p->caption()).arg(scale).arg(p->width())));
                    QVERIFY(!p->grab().isNull());
                }
                for (MapCanvas *c : {users(), messages(), rooms()}) {
                    QVERIFY(c->message().isEmpty() && !c->hits().isEmpty());
                    for (const MapHit &h : c->hits()) QVERIFY(QRectF(QPointF(0, 0), QSizeF(c->contentsRect().size())).contains(h.area));
                }
            }
            // the smallest window: the panes give way, nothing leaves its box
            m_app.mw->resize(S(800), S(600));
            QTest::qWait(20);
            for (MapPane *p : tab()->findChildren<MapPane *>())
                QVERIFY2(p->legendFits(), qPrintable(QStringLiteral("%1 at %2, 800 wide: %3").arg(p->caption()).arg(scale).arg(p->width())));
            m_app.stop();
        }
        setUiScale(1.0);
        installClassicLook(qApp);
        open();
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstMapOctomx t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_map_octomx.moc"

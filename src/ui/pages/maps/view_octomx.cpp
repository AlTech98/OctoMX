// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "OctoMX" of the Networks page (docs/designs/network-maps/octomx.md): who is online and to whom this
// computer is linked, messages per minute by kind, the chat rooms, and the list of users.
#include "ui/pages/maps/network_view.h"

#include <QtGui/QPainter>
#include <QtWidgets/QMenu>

#include <algorithm>
#include <climits>
#include <cmath>

#include "mx/maps/octomx_map.h"
#include "mx/services.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/pages/chat_page.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_draw.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/networks/network_tab.h"

namespace mx::ui {

namespace om = mx::octomxmap;

namespace {
const QString kLinkedColor = QString(keys::colors::Available), kKnownColor = QString(keys::colors::TransferComplete),
              kHotColor = QString(keys::colors::TransferBusy), kYouColor = QString(keys::colors::TransferConnecting),
              kIgnoredColor = QString(keys::colors::InactiveText), kTheyColor = QString(keys::colors::CanJoinDownload),
              kRelayColor = QString(keys::colors::SlotOne);
constexpr int kNamesOfOthers = 100;     // with more users known through others, only those of the Hotlist get a name
constexpr int kRateSteps = 30;          // "per minute" is the mean of the last 5 minutes: 30 steps of 10 seconds

QVariant extra(const MapNode &n, const char *key) { return n.extra.value(QLatin1String(key)); }
bool isUser(const MapNode &n) { return n.kind == om::User; }
bool isRelayed(const MapNode &n) { return n.transport == QLatin1String("relay"); }
bool isLink(const MapNode &n) { return n.state == om::Linked || n.state == om::Waiting; }

QString colorKeyOf(const MapNode &n)
{
    if (extra(n, om::kIgnored).toBool()) return kIgnoredColor;
    if (extra(n, om::kHotlist).toBool()) return kHotColor;
    return n.state == om::Linked ? kLinkedColor : n.state == om::Waiting ? kYouColor : kKnownColor;
}

UserRef userOf(const NetRow &r)
{
    UserRef u;
    if (!r.hasNode || !isUser(r.node)) return u;
    u.net = Net::Overlay;
    u.id = extra(r.node, om::kUser).toString();
    u.name = r.node.name;
    if (!r.node.address.endsWith(QLatin1String(".i2p"))) u.address = r.node.address;
    return u;
}

// the sum of the last `steps` values; the gaps (the network was off) are left out and not counted in *had
qint64 sumOf(const MapHistory &h, const QString &counter, int steps, int *had = nullptr)
{
    const QList<qint64> v = h.values.value(counter);
    qint64 sum = 0;
    int n = 0;
    for (qsizetype i = qMax<qsizetype>(0, v.size() - steps); i < v.size(); ++i)
        if (v.at(i) >= 0) {
            sum += v.at(i);
            ++n;
        }
    if (had) *had = n;
    return sum;
}

// one that comes less than once a minute is shown as 1, so that it differs from none at all; the tool tip has the numbers
qint64 perMinute(const MapHistory &h, const QString &counter)
{
    int had = 0;
    const qint64 sum = sumOf(h, counter, kRateSteps, &had);
    if (sum <= 0 || had == 0 || h.stepMs <= 0) return 0;
    return qMax<qint64>(1, qRound64(double(sum) * 60000.0 / (double(had) * h.stepMs)));
}
}

class OctomxView : public NetworkView {
    Q_OBJECT
public:
    using NetworkView::NetworkView;
    QList<RowColumn> columns() const override;
    QWidget *createPanes(QWidget *parent) override;
    void showMap(const NetworkMap &map, const MapHistory &history) override;
    bool nodeHasRow(const MapNode &n) const override { return n.kind != om::Room; }
    QString headerWords(const NetworkMap &map) const override;
    void extendMenu(QMenu *menu, const QList<NetRow> &rows) override;

private:
    void paintUsers(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void paintMessages(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void paintRooms(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void openRoom(const QString &id);
    MainWindow *mainWindow() const { return qobject_cast<MainWindow *>(tab()->window()); }
    QString stateWords(const MapNode &n) const;
    QString addressWords(const MapNode &n) const;
    QString openedWords(const MapNode &n) const { return !isLink(n) ? QString() : n.inbound ? tr("they called") : tr("you called"); }
    QString linkWords(const MapNode &n) const { return isRelayed(n) ? tr("relayed") : n.transport.toUpper(); }
    QString tipOf(const MapNode &n) const;
    // the ages in the picture belong to it: with Pause they stay as they are
    QString timeSince(qint64 then) const { return then > 0 ? fmt::etaText(int(qBound(qint64(0), qint64((m_map.taken - then) / 1000), qint64(INT_MAX)))) : QString(); }
    QString ago(qint64 then) const
    {
        //: how long ago something was, %1: "3 s", "4 min 12 s"
        return then > 0 ? tr("%1 ago").arg(timeSince(then)) : QString();
    }

    NetworkMap m_map;
    MapHistory m_history;
    MapCanvas *m_users = nullptr, *m_messages = nullptr, *m_rooms = nullptr;
};

// ------------------------------------------------------------------------------------------------ words

QString OctomxView::stateWords(const MapNode &n) const
{
    switch (n.state) {
    case om::Linked: return tr("Linked");
    case om::Waiting: return tr("Connecting: not known yet who it is");
    default: return tr("Through others");
    }
}

QString OctomxView::addressWords(const MapNode &n) const
{
    return isRelayed(n) ? tr("through another user") : shownAddress(n.address);
}

QString OctomxView::tipOf(const MapNode &n) const
{
    QStringList l;
    l << (n.name.isEmpty() ? stateWords(n) : n.name);
    if (extra(n, om::kHotlist).toBool()) l << tr("On your Hotlist");
    if (extra(n, om::kIgnored).toBool()) l << tr("You ignore this user");
    if (n.state == om::Linked) {
        l << (isRelayed(n) ? tr("Linked to you through another user (relayed)") : n.inbound ? tr("Linked to you: they called your computer")
                                                                                             : tr("Linked to you: your computer called"));
        if (n.since > 0) l << tr("Link up for: %1").arg(timeSince(n.since));
    } else if (n.state == om::Known) {
        l << tr("Online, known through other users. How far away is not known");
    }
    if (!n.address.isEmpty() && !isRelayed(n))
        l << tr("Address: %1").arg(shownAddress(n.address)) + (isLink(n) && !n.transport.isEmpty() ? QStringLiteral(" (%1)").arg(linkWords(n)) : QString());
    if (n.size >= 0) l << tr("Shared files, as the user says: %1").arg(fmt::number(n.size));
    if (const QString s = extra(n, om::kProgram).toString(); !s.isEmpty()) l << tr("Program: %1").arg(s);
    if (const QString s = extra(n, om::kLine).toString(); !s.isEmpty()) l << tr("Connection: %1").arg(coreText(s));
    if (const qint64 t = extra(n, om::kOnline).toLongLong(); t > 0) l << tr("Online for, as the user says: %1").arg(timeSince(t));
    if (n.heard > 0) l << tr("Last heard: %1").arg(ago(n.heard));
    return l.join(QLatin1Char('\n'));
}

QString OctomxView::headerWords(const NetworkMap &map) const
{
    int links = 0, in = 0;
    for (const MapNode &n : map.nodes)
        if (n.kind != om::Room && n.state == om::Linked) {
            ++links;
            in += n.inbound ? 1 : 0;
        }
    //: header of the OctoMX tab: how many links other computers opened to this one
    return links > 0 ? tr("%1 of %2 links opened by others").arg(in).arg(links) : QString();
}

// ------------------------------------------------------------------------------------------------ list

QList<RowColumn> OctomxView::columns() const
{
    // a row without a node: a bootstrap peer that is not linked, or the map is not read
    auto rowColor = [](const NetRow &r) { return r.hasNode ? color(colorKeyOf(r.node)) : QColor(); };
    auto col = [&](const QString &title, int width, bool right, std::function<QString(const NetRow &)> text, std::function<QVariant(const NetRow &)> sort = {}) {
        RowColumn c;
        c.title = title;
        c.width = width;
        c.right = right;
        c.text = std::move(text);
        c.sort = std::move(sort);
        c.color = rowColor;
        return c;
    };
    RowColumn name = columns::name(150), address = columns::address(150);
    name.color = address.color = rowColor;
    address.fill = true;
    address.text = [this](const NetRow &r) { return r.hasNode ? addressWords(r.node) : ServerModel::rowAddress(r); };
    return {
        name,
        //: column of the list of users: "Hotlist" or "Ignored"
        col(tr("List"), 56, false, [](const NetRow &r) {
            return !r.hasNode ? QString() : extra(r.node, om::kIgnored).toBool() ? tr("Ignored") : extra(r.node, om::kHotlist).toBool() ? tr("Hotlist") : QString();
        }),
        col(QObject::tr("State"), 100, false, [this](const NetRow &r) {
            if (r.hasNode) return r.node.state == om::Waiting ? QObject::tr("Connecting...") : stateWords(r.node);
            const QString s = ServerModel::serverStatusText(r.server);
            return s.isEmpty() ? QObject::tr("Not connected") : s;
        }),
        address,
        col(tr("Opened"), 80, false, [this](const NetRow &r) { return r.hasNode ? openedWords(r.node) : QString(); }),
        col(tr("Link"), 56, false, [this](const NetRow &r) { return r.hasNode && isLink(r.node) ? linkWords(r.node) : QString(); }),
        col(tr("Files"), 60, true, [](const NetRow &r) { return r.hasNode && r.node.size >= 0 ? fmt::number(r.node.size) : QString(); },
            [](const NetRow &r) { return QVariant(r.hasNode ? r.node.size : qint64(-1)); }),
        // sorted by the time itself: the shortest first
        col(tr("Online for"), 84, true, [this](const NetRow &r) { return timeSince(extra(r.node, om::kOnline).toLongLong()); },
            [](const NetRow &r) { return QVariant(-extra(r.node, om::kOnline).toLongLong()); }),
        col(tr("Last heard"), 84, true, [this](const NetRow &r) { return r.hasNode ? ago(r.node.heard) : QString(); },
            [](const NetRow &r) { return QVariant(r.hasNode ? -r.node.heard : qint64(0)); }),
    };
}

void OctomxView::extendMenu(QMenu *menu, const QList<NetRow> &rows)
{
    QList<UserRef> users;
    QStringList ids;
    bool allIgnored = true;
    for (const NetRow &r : rows) {
        const UserRef u = userOf(r);
        if (!u.isValid()) continue;
        users << u;
        ids << r.id;
        allIgnored = allIgnored && core()->users()->isIgnored(u);
    }
    const UserRef one = users.value(0);
    const int count = int(rows.size()), can = one.isValid() ? core()->users()->userActions(one) : 0;
    menu->addSeparator();
    auto single = [&](const QString &text, int needs, void (MainWindow::*open)(const UserRef &)) {
        QAction *a = menu->addAction(text, this, [this, one, open] { if (MainWindow *w = mainWindow()) (w->*open)(one); });
        a->setEnabled(can & needs);
        selmenu::oneRow(a, count);
    };
    single(ChatRoomView::tr("Browse"), UserService::CanBrowseUser, &MainWindow::openBrowse);
    single(ChatRoomView::tr("Send Message"), UserService::CanMessageUser, &MainWindow::openPrivateMessage);
    single(ChatRoomView::tr("Whois"), UserService::CanWhoisUser, &MainWindow::openWhois);
    QAction *hot = menu->addAction(ChatRoomView::tr("Add To Hotlist"), this, [this, users] {
        for (const UserRef &u : users) core()->users()->addToHotlist(u);
    });
    // Unignore when every one of them is ignored, as in a chat room
    const bool off = !users.isEmpty() && allIgnored;
    QAction *ign = menu->addAction(off ? ChatRoomView::tr("Unignore") : ChatRoomView::tr("Ignore"), this, [this, users, off] {
        for (const UserRef &u : users) core()->users()->ignore(u, !off);
    });
    for (QAction *a : {hot, ign}) {
        a->setEnabled(!users.isEmpty());
        selmenu::targets(a, ids);
    }
}

// ------------------------------------------------------------------------------------------------ panes

QWidget *OctomxView::createPanes(QWidget *parent)
{
    using mapdraw::Shape;
    auto keep = [this](ProportionalSplitter *s, const char *name, const QList<int> &sizes) {
        s->setObjectName(QLatin1String(name));
        const QString key = keys::ui::splitterKey(s->objectName());
        const QByteArray st = core()->settings()->value(key).toByteArray();
        if (st.isEmpty() || !s->restoreState(st)) s->setSizes(sizes);
        connect(s, &QSplitter::splitterMoved, this, [this, s, key] { core()->settings()->setValue(key, s->saveState()); });
    };
    m_users = new MapCanvas;
    m_users->setObjectName(QStringLiteral("octomxUsers"));
    m_users->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { paintUsers(p, r, hits); });
    m_messages = new MapCanvas;
    m_messages->setObjectName(QStringLiteral("octomxMessages"));
    m_messages->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { paintMessages(p, r, hits); });
    m_rooms = new MapCanvas;
    m_rooms->setObjectName(QStringLiteral("octomxRooms"));
    m_rooms->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { paintRooms(p, r, hits); });
    addCanvas(m_users);
    addCanvas(m_messages, false);
    addCanvas(m_rooms, false);
    connect(m_rooms, &MapCanvas::activated, this, &OctomxView::openRoom);

    auto *across = new ProportionalSplitter(Qt::Horizontal, parent);
    auto *users = new MapPane(tr("Users online (size = shared files)"), m_users);
    users->setLegend({{kLinkedColor, tr("linked"), Shape::Full},
                      {kKnownColor, tr("through others"), Shape::Ring},
                      {kHotColor, tr("Hotlist"), Shape::Full},
                      {kKnownColor, tr("you called"), Shape::Square},
                      {kTheyColor, tr("they called"), Shape::Square},
                      {kRelayColor, tr("relayed"), Shape::Square}});
    across->addWidget(users);
    auto *side = new ProportionalSplitter(Qt::Vertical, across);
    auto *messages = new MapPane(tr("Messages per minute"), m_messages);
    messages->setLegend({{kKnownColor, tr("received")}, {kYouColor, tr("sent")}});
    side->addWidget(messages);
    auto *rooms = new MapPane(tr("Chat rooms by users"), m_rooms);
    rooms->setLegend({{kLinkedColor, tr("you are in")}, {kKnownColor, tr("others")}});
    side->addWidget(rooms);
    across->addWidget(side);
    keep(side, "octomxMapSide", {S(150), S(150)});
    keep(across, "octomxMapPanes", {S(680), S(330)});
    return across;
}

void OctomxView::showMap(const NetworkMap &map, const MapHistory &history)
{
    m_map = map;
    m_history = history;
    // not running although it is switched on (disconnected, or waiting): the network's own words
    if (!map.figures.contains(QLatin1String(om::kYou))) {
        const QString why = ServerModel::networkStateText(core()->network()->status(Net::Overlay), true);
        for (MapCanvas *c : {m_users, m_messages, m_rooms})
            if (c->message().isEmpty()) c->setMessage(why);
    }
    for (MapCanvas *c : {m_users, m_messages, m_rooms}) c->refresh();
    tab()->list()->viewport()->update();   // the times of the rows that did not change
}

void OctomxView::openRoom(const QString &id)
{
    for (const MapNode &n : std::as_const(m_map.nodes)) {
        if (n.kind != om::Room || n.id != id) continue;
        MainWindow *w = mainWindow();
        auto *chat = w ? qobject_cast<ChatPage *>(w->page(QStringLiteral("chat"))) : nullptr;
        if (!chat) return;
        // the Chat page joins it (it has a limit of rooms), or fronts it when it is open there. The map stays on the screen
        // while a room is being entered: its bar turns green
        chat->join(n.name);
        if (n.state == om::Joined) w->showPage(QStringLiteral("chat"));
        return;
    }
}

// You in the middle. Inside the dotted line the links, outside it who is known through others: how far away they are is
// not known, so their distance from the line says nothing. Place and distance come from the user's id
void OctomxView::paintUsers(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const QFontMetrics fm(p.font());
    const QPointF mid = QRectF(r).center();
    const double lineX = r.width() * 0.29, lineY = r.height() * 0.37;
    const double edgeX = r.width() / 2.0 - S(12), edgeY = r.height() / 2.0 - S(12);
    const QColor faint = color(keys::colors::InactiveText);

    QList<const MapNode *> links, known;
    qint64 most = 1;
    for (const MapNode &n : m_map.nodes) {
        if (n.kind == om::Room) continue;
        (isLink(n) ? links : known) << &n;
        most = qMax(most, n.size);
    }
    // a dot's place: the angle from the first four bytes of the id, the distance from the next four
    auto spot = [&](const MapNode &n) {
        const double a = mapdraw::angleOf(n.place, n.id);
        const double t = mapdraw::angleOf(n.place, n.id + QLatin1Char('+'), n.place.size() >= 8 ? 32 : 0) / (2 * M_PI);
        const double from = isLink(n) ? 0.45 : 1.14, to = 0.9;
        const double x0 = lineX * from, y0 = lineY * from;
        const double x1 = isLink(n) ? lineX * to : qMax(x0, edgeX), y1 = isLink(n) ? lineY * to : qMax(y0, edgeY);
        return mid + QPointF(std::cos(a) * (x0 + (x1 - x0) * t), std::sin(a) * (y0 + (y1 - y0) * t));
    };

    mapdraw::Labels labels(&p, r);
    // the words of the picture first: no name covers them
    auto words = [&](const QRect &where, int align, const QString &text) {
        const QString s = fmt::elide(text, fm, where.width());
        const int w = fm.horizontalAdvance(s);
        const QRect a(align == Qt::AlignHCenter ? where.center().x() - w / 2 : where.left(), where.top(), w + S(2), where.height());
        p.fillRect(a, color(keys::colors::GraphBackground));
        p.setPen(faint);
        draw::text(&p, a, Qt::AlignLeft, s);
        labels.block(a);
    };
    const int th = fm.height();
    if (r.height() >= S(90)) {
        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(faint, uiLine(), Qt::DotLine));
        p.drawEllipse(mid, lineX, lineY);
        p.restore();
        words(QRect(int(mid.x() - lineX), int(mid.y() - lineY) - th / 2, int(2 * lineX), th), Qt::AlignHCenter, tr("linked to you"));
        QString under = known.isEmpty() ? QString() : tr("outside the line: online, known through other users");
        if (m_map.nodesLeftOut > 0) {
            const qint64 all = links.size() + known.size() + m_map.nodesLeftOut;
            under += QStringLiteral(" (%1)").arg(tr("%1 of %2 shown").arg(fmt::number(all - m_map.nodesLeftOut), fmt::number(all)));
        }
        if (!under.isEmpty()) words(QRect(r.left() + S(6), r.bottom() - th - S(2), r.width() - S(12), th), Qt::AlignLeft, under);
        if (links.isEmpty() && known.isEmpty())
            words(QRect(r.left() + S(6), int(mid.y()) + S(24), r.width() - S(12), th), Qt::AlignHCenter, tr("no other user yet"));
    }

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    for (const bool relayed : {false, true})     // the broken lines last: no other line hides them
        for (const MapNode *n : std::as_const(links)) {
            if (isRelayed(*n) != relayed) continue;
            QPen pen(color(relayed ? kRelayColor : n->inbound ? kTheyColor : kKnownColor), uiLine());
            pen.setCapStyle(Qt::FlatCap);
            if (relayed) pen.setDashPattern({3, 2});
            p.setPen(pen);
            p.drawLine(mid, spot(*n));
        }
    p.restore();

    const QRectF you = mapdraw::dot(&p, mid, S(12), color(kYouColor));
    labels.block(you);
    QStringList tip{tr("You: %1").arg(m_map.figures.value(QLatin1String(om::kYou)).toString())};
    if (m_map.figures.value(QLatin1String(om::kHidden)).toBool()) tip << tr("Hidden: this network runs only over I2P");
    else tip << tr("Files you share here: %1").arg(fmt::number(m_map.figures.value(QLatin1String(om::kFiles)).toLongLong()));
    hits << MapHit{QString(), you, tip.join(QLatin1Char('\n'))};

    struct Name { QRectF dot; QString text; QColor color; int rank; qint64 size; };
    QList<Name> names;
    const bool nameOthers = known.size() <= kNamesOfOthers;
    for (const QList<const MapNode *> *l : {&known, &links})
        for (const MapNode *n : *l) {
            const bool hot = extra(*n, om::kHotlist).toBool();
            const QColor c = color(colorKeyOf(*n));
            const mapdraw::Shape shape = n->state == om::Linked ? mapdraw::Shape::Full : n->state == om::Waiting ? mapdraw::Shape::SquareRing : mapdraw::Shape::Ring;
            const QRectF d = mapdraw::dot(&p, spot(*n), mapdraw::sizeOf(n->size, most, S(6), S(16)), c, shape);
            labels.block(d);
            hits << MapHit{n->id, d, tipOf(*n)};
            if (hot || isLink(*n) || nameOthers)
                names << Name{d, n->name, hot ? c : isLink(*n) ? color(keys::colors::GraphText) : faint, hot ? 0 : isLink(*n) ? 1 : 2, n->size};
        }
    labels.put(you, tr("You"), color(kYouColor));
    std::stable_sort(names.begin(), names.end(), [](const Name &a, const Name &b) { return a.rank != b.rank ? a.rank < b.rank : a.size > b.size; });
    for (const Name &n : std::as_const(names)) labels.put(n.dot, n.text, n.color);
}

void OctomxView::paintMessages(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const QString titles[om::MessageKinds] = {tr("Presence"), tr("Room list"), tr("Rooms"), tr("Searches"), tr("Relayed"), tr("Hash links")};
    const QString what[om::MessageKinds] = {
        tr("Every user says about once a minute that they are online"),
        tr("The members of a chat room tell the others that it is there"),
        tr("Chat, and who is in a room; also of rooms you are not in and only pass on"),
        tr("Searches for files, by words or for more sources"),
        tr("Private messages and calls for users without a direct link, passed on by others"),
        tr("Which hashes of different networks belong to the same file"),
    };
    const bool hidden = m_map.figures.value(QLatin1String(om::kHidden)).toBool();
    QList<mapdraw::Bar> rows;
    for (int k = 0; k < om::MessageKinds; ++k) {
        if (!om::speaksOf(k, hidden)) continue;
        const QString in = om::counterName(k, false, hidden), out = om::counterName(k, true, hidden);
        mapdraw::Bar b;
        b.label = titles[k];
        b.values = {perMinute(m_history, in), perMinute(m_history, out)};
        b.colorKeys = QStringList{kKnownColor, kYouColor};
        const int all = int(m_history.values.value(in).size());
        b.tip = titles[k] + QLatin1Char('\n') + what[k] + QLatin1Char('\n')
              + tr("Last 5 minutes: %1 received, %2 sent").arg(fmt::number(sumOf(m_history, in, kRateSteps)), fmt::number(sumOf(m_history, out, kRateSteps)))
              + QLatin1Char('\n') + tr("Last hour: %1 received, %2 sent").arg(fmt::number(sumOf(m_history, in, all)), fmt::number(sumOf(m_history, out, all)));
        rows << b;
    }
    mapdraw::bars(&p, r, rows, true, &hits);
}

void OctomxView::paintRooms(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    QList<const MapNode *> rooms;
    for (const MapNode &n : m_map.nodes)
        if (n.kind == om::Room) rooms << &n;
    std::stable_sort(rooms.begin(), rooms.end(), [](const MapNode *a, const MapNode *b) { return a->size > b->size; });
    QList<mapdraw::Bar> rows;
    for (const MapNode *n : std::as_const(rooms)) {
        const bool in = n->state == om::Joined;
        mapdraw::Bar b;
        b.label = n->name;
        b.id = n->id;
        b.values = {n->size};
        b.colorKeys = QStringList{in ? kLinkedColor : kKnownColor};
        QStringList tip{n->name};
        if (const QString t = extra(*n, om::kTopic).toString(); !t.isEmpty()) tip << t;
        tip << tr("Users: %1. The number can be a few minutes old").arg(fmt::number(n->size))
            << (in ? tr("You are in this room. Double click: show it") : tr("Double click: enter this room"));
        b.tip = tip.join(QLatin1Char('\n'));
        rows << b;
    }
    mapdraw::bars(&p, r, rows, false, &hits);
}

NetworkView *createOctomxView(NetworkTab *tab)
{
    return new OctomxView(tab);
}

} // namespace mx::ui

#include "view_octomx.moc"

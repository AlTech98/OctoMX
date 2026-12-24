// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Gnutella" of the Networks page (docs/designs/network-maps/gnutella.md): who answered the last search,
// in rings by hops behind the ultrapeers; messages of the last minute by kind; the search table the ultrapeers hold.
#include "ui/pages/maps/network_view.h"

#include <QtCore/QCoreApplication>
#include <QtGui/QPainter>
#include <QtWidgets/QWidget>

#include <algorithm>
#include <cmath>

#include "mx/maps/gnutella_map.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_draw.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/networks/network_tab.h"

namespace mx::ui {

namespace {
using namespace mx::gnutmap;
using mapdraw::Shape;

constexpr double kInner = 0.27;              // the ring of the ultrapeers, as a part of the way to the edge

QString keyOf(QLatin1StringView k) { return QString(k); }
QString usersText(qint64 n) { return QObject::tr("%1 user(s)", nullptr, int(n)).arg(fmt::number(n)); }
QString filesText(qint64 n) { return QObject::tr("%1 file(s)", nullptr, int(n)).arg(fmt::number(n)); }

// "GTK-Gnutella/1.2.2 (2022-02-25; GTK2; Linux)" without what is in brackets
QString shortProgram(const QString &name) { return name.section(QStringLiteral(" ("), 0, 0).trimmed(); }

// the program of a row. A remembered ultrapeer without one has its address or host name as its name
QString programOf(const NetRow &r)
{
    if (r.hasNode) return r.node.name;
    if (r.server.name == r.server.address) return QString();
    return r.server.isStatic ? shownAddress(r.server.name) : r.server.name;
}

struct AnswerLook { QLatin1StringView color; Shape shape; };
AnswerLook lookOf(int state)
{
    switch (Answer(state)) {
    case Answer::Firewalled: return {keys::colors::TransferConnecting, Shape::Ring};
    case Answer::Busy: return {keys::colors::TransferBusy, Shape::SquareRing};
    default: return {keys::colors::Available, Shape::Full};
    }
}

QString tableText(int table)
{
    switch (Table(table)) {
    //: Gnutella, the search table at an ultrapeer: it has the table as it is now
    case Table::Current: return QObject::tr("sent");
    //: Gnutella, the search table at an ultrapeer: the shared files changed since it was sent
    case Table::Old: return QObject::tr("old, sent again soon");
    //: Gnutella, the search table at an ultrapeer
    case Table::NotSent: return QObject::tr("not sent");
    }
    return QString();
}

QString linkText(const MapNode &n)
{
    QStringList l;
    if (n.transport == QLatin1String("tls")) l << QStringLiteral("TLS");
    if (n.extra.value(xDeflate).toBool()) l << QStringLiteral("deflate");
    return l.join(QStringLiteral(", "));
}
} // namespace

class GnutellaView : public NetworkView {
public:
    using NetworkView::NetworkView;
    QList<RowColumn> columns() const override;
    QWidget *createPanes(QWidget *parent) override;
    void showMap(const NetworkMap &map, const MapHistory &history) override;
    QString headerWords(const NetworkMap &map) const override;

private:
    struct Up { QString id; const MapNode *node = nullptr; int found = 0; };   // no node: it was linked during the search
    const MapRun *run() const { return m_map.runs.isEmpty() ? nullptr : &m_map.runs.first(); }
    QList<Up> ultrapeers() const;
    void placeUltrapeers();
    QString nodeState(const MapNode &n) const;
    QString upTip(const Up &u) const;
    QString answerTip(const MapStep &s) const;
    void paintAnswers(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void paintMessages(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void paintTable(QPainter &p, const QRect &r, QList<MapHit> &hits) const;

    NetworkMap m_map;
    MapHistory m_history;
    QHash<QString, double> m_angles;         // of the ultrapeers in the picture: kept while they are in it
    MapPane *m_answersPane = nullptr;
    MapCanvas *m_answers = nullptr, *m_messages = nullptr, *m_table = nullptr;
};

// ------------------------------------------------------------------------------------------------------ the list

QString GnutellaView::nodeState(const MapNode &n) const
{
    if (Link(n.state) == Link::Connecting) return QObject::tr("Connecting...");
    //: Networks, a Gnutella ultrapeer: the connection is open, the two programs introduce themselves
    if (Link(n.state) == Link::Greeting) return QObject::tr("Connected, waiting for its answer");
    const qint64 now = m_map.taken;
    //: Networks, a Gnutella ultrapeer. %1: "2 h 14 min"
    QString s = n.since > 0 && now > n.since ? QObject::tr("Connected for %1").arg(fmt::etaText(int((now - n.since) / 1000)))
                                             : QObject::tr("Connected");
    //: added to the state of a Gnutella ultrapeer, after "Connected for 2 h 14 min, "
    if (n.extra.value(xNoQueries).toBool()) s += QStringLiteral(", ") + QObject::tr("takes no searches now");
    return s;
}

QList<RowColumn> GnutellaView::columns() const
{
    const auto number = [](const QString &title, int width, auto value, auto text) {
        RowColumn c;
        c.title = title;
        c.width = width;
        c.right = true;
        c.text = [value, text](const NetRow &r) { const qint64 v = value(r); return v < 0 ? QString() : text(v); };
        c.sort = [value](const NetRow &r) { return QVariant(value(r)); };
        return c;
    };
    const auto extra = [](QLatin1String key) {
        return [key](const NetRow &r) { return r.hasNode && Link(r.node.state) == Link::Linked ? r.node.extra.value(key, -1).toLongLong() : qint64(-1); };
    };
    const auto bytes = [](qint64 v) { return fmt::size(v); };

    RowColumn program;
    program.title = QObject::tr("Program");
    program.width = 130;
    program.text = &programOf;
    RowColumn state = columns::state(170);
    state.text = [this](const NetRow &r) { return r.hasNode ? nodeState(r.node) : ServerModel::serverStatusText(r.server); };
    RowColumn link;
    //: Networks, column of the Gnutella ultrapeers: how the connection is made ("TLS, deflate")
    link.title = QObject::tr("Link");
    link.width = 70;
    link.text = [](const NetRow &r) { return r.hasNode ? linkText(r.node) : QString(); };
    RowColumn table;
    //: Networks, column of the Gnutella ultrapeers: whether it has our search table (QRP)
    table.title = QObject::tr("Search Table");
    table.width = 80;
    table.text = [](const NetRow &r) {
        return r.hasNode && Link(r.node.state) == Link::Linked ? tableText(r.node.extra.value(xTable).toInt()) : QString();
    };
    return {columns::address(130), program, state,
            number(QObject::tr("Ping"), 50, [](const NetRow &r) { return qint64(r.hasNode ? r.node.answerMs : -1); }, [](qint64 v) { return QObject::tr("%1 ms").arg(fmt::number(v)); }),
            number(QObject::tr("Received"), 62, extra(xBytesIn), bytes),
            number(QObject::tr("Sent"), 62, extra(xBytesOut), bytes),
            link, table,
            //: Networks, column of the Gnutella ultrapeers: users who answered the last search through it
            number(QObject::tr("Users Found"), 74, extra(xFound), [](qint64 v) { return fmt::number(v); })};
}

QString GnutellaView::headerWords(const NetworkMap &map) const
{
    const qint64 known = map.figures.value(figKnown, -1).toLongLong();
    //: Networks, the header of the Gnutella tab, after "Connected to 3 ultrapeers, ": how many others it remembers
    return known < 0 ? QString() : QObject::tr("%1 known").arg(fmt::number(known));
}

// ----------------------------------------------------------------------------------------------------- the panes

QWidget *GnutellaView::createPanes(QWidget *parent)
{
    const auto canvas = [](const char *name) {
        auto *c = new MapCanvas;
        c->setObjectName(QString::fromLatin1(name));
        return c;
    };
    auto *all = new ProportionalSplitter(Qt::Horizontal, parent);
    m_answers = canvas("gnutAnswers");
    m_answers->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { paintAnswers(p, r, hits); });
    m_answersPane = new MapPane(QObject::tr("Who answered your last search"), m_answers, all);
    m_answersPane->setLegend({{keyOf(keys::colors::CanJoinDownload), QObject::tr("ultrapeer"), Shape::Square},
                              //: Gnutella: a user others can connect to
                              {keyOf(keys::colors::Available), QObject::tr("direct"), Shape::Full},
                              {keyOf(keys::colors::TransferConnecting), QObject::tr("firewalled"), Shape::Ring},
                              //: Gnutella: a user without a free upload slot
                              {keyOf(keys::colors::TransferBusy), QObject::tr("busy"), Shape::SquareRing}});
    auto *right = new ProportionalSplitter(Qt::Vertical, all);
    m_messages = canvas("gnutMessages");
    m_messages->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { paintMessages(p, r, hits); });
    auto *messages = new MapPane(QObject::tr("Messages in the last minute"), m_messages, right);
    messages->setLegend({{keyOf(keys::colors::TransferComplete), QObject::tr("received"), Shape::Square},
                         {keyOf(keys::colors::TransferConnecting), QObject::tr("sent", "messages"), Shape::Square}});
    m_table = canvas("gnutTable");
    m_table->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { paintTable(p, r, hits); });
    auto *table = new MapPane(QObject::tr("Search table for the ultrapeers"), m_table, right);
    //: Gnutella: the part of the search table that is used
    table->setLegend({{keyOf(keys::colors::CanJoinDownload), QObject::tr("used"), Shape::Square}});
    right->addWidget(messages);
    right->addWidget(table);
    right->setSizes({S(150), S(130)});
    all->addWidget(m_answersPane);
    all->addWidget(right);
    all->setStretchFactor(0, 2);
    all->setStretchFactor(1, 1);
    all->setSizes({S(640), S(340)});
    addCanvas(m_answers);
    addCanvas(m_messages, false);
    addCanvas(m_table, false);
    return all;
}

void GnutellaView::showMap(const NetworkMap &map, const MapHistory &history)
{
    m_map = map;
    m_history = history;
    placeUltrapeers();
    QString caption = QObject::tr("Who answered your last search");
    if (const MapRun *r = run()) {
        //: Networks, the Gnutella tab. %1: the words of the user's search, %2: "74 users"
        caption = QObject::tr("Who answered \"%1\": %2").arg(r->subject.size() > 40 ? r->subject.left(38) + QStringLiteral("...") : r->subject, usersText(r->answered));
        if (r->stepsLeftOut > 0)
            //: added to "Who answered ...: 812 users"; %1: a number
            caption += QStringLiteral(", ") + QObject::tr("%1 shown").arg(fmt::number(r->steps.size()));
    }
    m_answersPane->setCaption(caption);
    // the frame has set its own sentence (the network is off) or none
    if (m_answers->message().isEmpty()) {
        if (m_map.nodes.isEmpty() && !run()) m_answers->setMessage(QObject::tr("No ultrapeer is connected yet."));
        if (m_history.values.isEmpty()) m_messages->setMessage(QObject::tr("The first numbers come a few seconds after the start."));
        if (m_map.figures.value(figSlotsUsed).toInt() == 0)
            m_table->setMessage(QObject::tr("The search table is empty: no file is shared here, so the ultrapeers pass no searches on to you."));
    }
    redraw();
    tab()->list()->viewport()->update();     // "Connected for 5 min" grows while the row stays the same
}

// the linked ones and those being connected, then those that brought an answer and are gone
QList<GnutellaView::Up> GnutellaView::ultrapeers() const
{
    QHash<QString, int> found;
    QStringList order;
    if (const MapRun *r = run())
        for (const MapStep &s : r->steps)
            if (++found[s.from] == 1) order << s.from;
    QList<Up> l;
    QSet<QString> here;
    for (const MapNode &n : m_map.nodes) {
        l << Up{n.id, &n, found.value(n.id)};
        here.insert(n.id);
    }
    for (const QString &id : std::as_const(order))
        if (!here.contains(id)) l << Up{id, nullptr, found.value(id)};
    return l;
}

// An ultrapeer gets its angle from its id. When another one is too near, the next free place; it keeps that as long as it
// is in the picture, whoever comes or goes.
void GnutellaView::placeUltrapeers()
{
    constexpr double kTurn = 2 * M_PI;
    const QList<Up> ups = ultrapeers();
    QHash<QString, double> kept;
    for (const Up &u : ups)
        if (const auto it = m_angles.constFind(u.id); it != m_angles.constEnd()) kept.insert(u.id, *it);
    const double apart = qMin(1.2, kTurn / qMax(1, int(ups.size())) * 0.6);
    const auto isFree = [&](double a) {
        for (const double b : std::as_const(kept)) {
            const double d = std::abs(std::remainder(a - b, kTurn));
            if (d < apart) return false;
        }
        return true;
    };
    for (const Up &u : ups) {
        if (kept.contains(u.id)) continue;
        const double wish = mapdraw::angleOf({}, u.id);
        double at = wish;
        for (int i = 0; i < 72 && !isFree(at); ++i) at = std::fmod(wish + (i + 1) * kTurn / 72, kTurn);
        kept.insert(u.id, at);
    }
    m_angles = kept;
}

QString GnutellaView::upTip(const Up &u) const
{
    QStringList l;
    const QString address = shownAddress(u.id);
    if (!u.node) {
        l << address << QObject::tr("Ultrapeer, no longer connected");
    } else {
        const MapNode &n = *u.node;
        if (!n.name.isEmpty()) l << n.name;
        l << address << nodeState(n);
        const QString how = linkText(n);
        if (!how.isEmpty()) l << how;
        if (n.answerMs >= 0) l << QObject::tr("Ping: %1 ms").arg(fmt::number(n.answerMs));
        if (Link(n.state) == Link::Linked) {
            l << QObject::tr("Received %1, sent %2").arg(fmt::size(n.extra.value(xBytesIn).toLongLong()), fmt::size(n.extra.value(xBytesOut).toLongLong()));
            l << QObject::tr("Messages received: %1, sent: %2").arg(fmt::number(n.extra.value(xMessagesIn).toLongLong()), fmt::number(n.extra.value(xMessagesOut).toLongLong()));
            l << QObject::tr("Search table: %1").arg(tableText(n.extra.value(xTable).toInt()));
            if (n.extra.value(xPushProxy).toBool()) l << QObject::tr("Passes requests on to you (push proxy)");
        }
    }
    if (u.found > 0) l << QObject::tr("Users found through it: %1").arg(fmt::number(u.found));
    if (const MapRun *r = run())
        for (const MapStep &s : r->steps)
            if (s.from == u.id && s.extra.value(xHops).toInt() == 0)
                //: Gnutella: the ultrapeer has matching files too. %1: "3 files"
                l << QObject::tr("It answered the search itself: %1").arg(filesText(s.results));
    return l.join(QLatin1Char('\n'));
}

QString GnutellaView::answerTip(const MapStep &s) const
{
    QStringList l;
    const QString program = s.extra.value(xProgram).toString(), address = s.extra.value(xAddress).toString();
    if (!program.isEmpty()) l << program;
    //: the address a Gnutella user's answer names; %1: "192.0.2.18:6346"
    if (!address.isEmpty()) l << QObject::tr("Says it is at %1").arg(shownAddress(address));
    if (s.extra.value(xFirewalled).toBool()) l << QObject::tr("firewalled");
    if (Answer(s.state) == Answer::Busy) l << QObject::tr("busy");
    l << QObject::tr("Matching files: %1").arg(fmt::number(s.results));
    const int hops = s.extra.value(xHops).toInt();
    //: Gnutella: how far the user is behind the ultrapeer %2. %1: a number, or "7 or more"
    l << QObject::tr("Hops: %1, through %2").arg(hops >= kFarthest ? QObject::tr("%1 or more").arg(kFarthest) : fmt::number(hops), shownAddress(s.from));
    if (const MapRun *r = run(); r && s.answered >= r->started)
        l << QObject::tr("Answered after %1 s").arg(fmt::number((s.answered - r->started + 500) / 1000));
    return l.join(QLatin1Char('\n'));
}

void GnutellaView::paintAnswers(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const QFontMetrics fm(p.font());
    const MapRun *search = run();
    const QList<Up> ups = ultrapeers();
    QString hint;
    if (!search) hint = QObject::tr("Search for something: the map shows who answers.");
    else if (search->steps.isEmpty())
        hint = search->ended ? QObject::tr("Nobody answered this search.")
             : search->asked == 0 ? QObject::tr("No ultrapeer has this search yet.") : QObject::tr("Waiting for answers...");
    const int hintH = hint.isEmpty() ? 0 : fm.height() + S(4);
    const QRectF area = QRectF(r).adjusted(S(12), S(8), -S(12), -S(8) - hintH);
    if (area.width() < S(30) || area.height() < S(20)) return;
    const QPointF mid = area.center();
    int farthest = 3;
    qint64 most = 1;
    if (search)
        for (const MapStep &s : search->steps) {
            farthest = qMax(farthest, s.extra.value(xHops).toInt());
            most = qMax<qint64>(most, s.results);
        }
    const auto way = [&](int hops) { return kInner + (1.0 - kInner) * hops / farthest; };
    const auto at = [&](double angle, double part) {
        return mid + QPointF(std::cos(angle) * part * area.width() / 2, std::sin(angle) * part * area.height() / 2);
    };
    const QColor textColor = color(keys::colors::GraphText), grid = color(keys::colors::ListGrid), faint = color(keys::colors::InactiveText);
    mapdraw::Labels labels(&p, r);

    // the rings, each with its number of hops at the bottom
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(Qt::NoBrush);
    for (int h = 0; h <= farthest; ++h) {
        p.setPen(QPen(h == 0 ? faint : grid, uiLine(), h == 0 ? Qt::SolidLine : Qt::DotLine));
        p.drawEllipse(mid, way(h) * area.width() / 2, way(h) * area.height() / 2);
    }
    p.restore();

    // the lines: from an ultrapeer to its users only the length of the way is known, so they are dotted
    const int wanted = qBound(2, m_map.figures.value(figWanted, 3).toInt(), 10);
    const double spread = qMin(2.4, 2 * M_PI / wanted * 0.95);
    struct Spot { const MapStep *step; QPointF at; };
    QList<Spot> spots;
    if (search)
        for (const MapStep &s : search->steps) {
            const int hops = s.extra.value(xHops).toInt();
            if (hops == 0) continue;         // the ultrapeer's own answer: in its tool tip
            const double base = m_angles.value(s.from);
            const double part = mapdraw::angleOf({}, s.node) / (2 * M_PI) - 0.5;
            spots << Spot{&s, at(base + part * spread, way(hops))};
            QColor c = color(lookOf(s.state).color);
            c.setAlpha(90);
            p.setPen(QPen(c, uiLine(), Qt::DotLine));
            p.drawLine(at(base, kInner), spots.last().at);
        }
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    for (const Up &u : ups) {
        if (!u.node) continue;
        const bool linked = Link(u.node->state) == Link::Linked;
        p.setPen(QPen(color(linked ? keys::colors::CanJoinDownload : keys::colors::TransferConnecting), linked ? S(2) : uiLine(),
                      linked ? Qt::SolidLine : Qt::DashLine));
        p.drawLine(mid, at(m_angles.value(u.id), kInner));
    }
    p.restore();

    p.setPen(faint);
    for (int h = 1; h <= farthest; ++h) {
        //: Gnutella, a ring of the picture: users that many hops behind the ultrapeers
        const QString t = QObject::tr("hops: %1").arg(h == kFarthest ? QObject::tr("%1 or more").arg(h) : QString::number(h));
        const QPointF c = at(M_PI / 2, way(h));
        const QRectF a(c.x() - fm.horizontalAdvance(t) / 2.0 - S(2), c.y() - fm.height() / 2.0, fm.horizontalAdvance(t) + S(4), fm.height());
        p.fillRect(a, color(keys::colors::GraphBackground));
        draw::text(&p, a.toAlignedRect(), Qt::AlignHCenter, t);
        labels.block(a);
    }

    for (const Spot &s : std::as_const(spots)) {
        const AnswerLook look = lookOf(s.step->state);
        const QRectF a = mapdraw::dot(&p, s.at, mapdraw::sizeOf(s.step->results, most, S(5), S(12)), color(look.color), look.shape);
        hits << MapHit{QString(), a, answerTip(*s.step)};
    }
    const QRectF me = mapdraw::dot(&p, mid, S(12), color(keys::colors::TransferConnecting));
    QStringList mine{QObject::tr("You: a leaf of the ultrapeers around you")};
    if (m_map.figures.value(figFirewalled).toBool()) mine << QObject::tr("firewalled");
    hits << MapHit{QString(), me, mine.join(QLatin1Char('\n'))};
    labels.block(me);

    QList<Up> byFound = ups;                 // labels: who brought the most comes first, those without a link last
    std::stable_sort(byFound.begin(), byFound.end(), [](const Up &a, const Up &b) {
        const auto rank = [](const Up &u) { return !u.node ? 2 : Link(u.node->state) == Link::Linked ? 0 : 1; };
        return rank(a) != rank(b) ? rank(a) < rank(b) : a.found > b.found;
    });
    QList<QRectF> squares;
    for (const Up &u : std::as_const(byFound)) {
        const bool linked = u.node && Link(u.node->state) == Link::Linked;
        const QRectF a = mapdraw::dot(&p, at(m_angles.value(u.id), kInner), S(11),
                                      color(linked ? keys::colors::CanJoinDownload : u.node ? keys::colors::TransferConnecting : keys::colors::InactiveText),
                                      linked ? Shape::Square : Shape::SquareRing);
        labels.block(a);
        squares << a;
        hits << MapHit{u.id, a, upTip(u)};
    }
    //: Gnutella, the middle of the picture
    labels.put(me, QObject::tr("You (leaf)"), color(keys::colors::TransferConnecting));
    for (int i = 0; i < byFound.size(); ++i) {
        const Up &u = byFound.at(i);
        QString t;
        if (!u.node) t = QObject::tr("no longer connected");
        else if (Link(u.node->state) != Link::Linked) t = QObject::tr("Connecting...");
        else {
            t = shortProgram(u.node->name);
            if (t.isEmpty()) t = shownAddress(u.node->address);
            if (u.node->answerMs >= 0) t += QStringLiteral(", ") + QObject::tr("%1 ms").arg(fmt::number(u.node->answerMs));
        }
        labels.put(squares.at(i), t, u.node ? textColor : faint);
    }
    if (!hint.isEmpty()) {
        p.setPen(textColor);
        const QRect line(r.left() + S(6), r.bottom() - hintH, r.width() - S(12), hintH);
        draw::text(&p, line, Qt::AlignHCenter, fmt::elide(hint, fm, line.width()));
    }
}

void GnutellaView::paintMessages(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const auto sum = [this](const QString &name, int last) {
        const QList<qint64> v = m_history.values.value(name);
        qint64 n = 0;
        for (int i = qMax(0, int(v.size()) - last); i < v.size(); ++i) n += qMax<qint64>(0, v.at(i));   // -1: the network was off
        return n;
    };
    const struct { QString label, what; } words[Messages] = {
        {QObject::tr("Queries"), QObject::tr("Queries: searches. Those received are from others, those sent are yours.")},
        {QObject::tr("Query hits"), QObject::tr("Query hits: answers to searches. Those sent name files you share.")},
        {QObject::tr("Push"), QObject::tr("Push: a user who cannot reach the other side asks it to connect instead.")},
        {QObject::tr("Ping, pong"), QObject::tr("Ping and pong: is the other side there, and which ultrapeers does it know.")},
        {QObject::tr("Search table"), QObject::tr("Search table: tells the ultrapeers which searches your files may match.")},
        {QObject::tr("Other"), QObject::tr("Other: messages about the connection itself.")},
    };
    const int minute = qMax(1, 60000 / qMax(1, m_history.stepMs));
    QList<mapdraw::Bar> rows;
    for (int k = 0; k < Messages; ++k) {
        const QString in = QLatin1String("in.") + kMessageNames[k], out = QLatin1String("out.") + kMessageNames[k];
        mapdraw::Bar b;
        b.label = words[k].label;
        b.values = {sum(in, minute), sum(out, minute)};
        b.colorKeys = {keyOf(keys::colors::TransferComplete), keyOf(keys::colors::TransferConnecting)};
        b.tip = words[k].what + QLatin1Char('\n')
              + QObject::tr("In the last minute: %1 received, %2 sent").arg(fmt::number(b.values.at(0)), fmt::number(b.values.at(1))) + QLatin1Char('\n')
              + QObject::tr("In the last hour: %1 received, %2 sent").arg(fmt::number(sum(in, 60 * minute)), fmt::number(sum(out, 60 * minute)));
        rows << b;
    }
    mapdraw::bars(&p, r, rows, true, &hits);
}

void GnutellaView::paintTable(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const QFontMetrics fm(p.font());
    const QByteArray cells = m_map.figures.value(figCells).toByteArray();
    const qint64 slots_ = m_map.figures.value(figSlots).toLongLong(), used = m_map.figures.value(figSlotsUsed).toLongLong();
    int linked = 0, current = 0;
    for (const MapNode &n : m_map.nodes) {
        if (Link(n.state) != Link::Linked) continue;
        ++linked;
        if (Table(n.extra.value(xTable).toInt()) == Table::Current) ++current;
    }
    //: Gnutella, the search table: %1 of %2 slots; %3: "187 files"
    const QStringList lines{QObject::tr("%1 of %2 slots used (%3)").arg(fmt::number(used), fmt::number(slots_), filesText(m_map.figures.value(figFiles).toLongLong())),
                            linked == 0 ? QObject::tr("No ultrapeer is connected yet.")
                            //: Gnutella: how many of the connected ultrapeers have the search table as it is now
                                        : QObject::tr("Ultrapeers that have it: %1 of %2").arg(fmt::number(current), fmt::number(linked))};
    const int textH = int(lines.size()) * fm.height() + S(4);
    const QRect grid = r.adjusted(S(5), S(5), -S(5), -textH - S(2));
    if (!cells.isEmpty() && grid.width() > 0 && grid.height() > 0) {
        int columns = 16;
        double best = 0;
        for (int c = 16; c <= cells.size(); c *= 2) {
            const double size = qMin(double(grid.width()) / c, double(grid.height()) / (double(cells.size()) / c));
            if (size > best) {
                best = size;
                columns = c;
            }
        }
        const int lineCount = (int(cells.size()) + columns - 1) / columns;
        const double w = double(grid.width()) / columns, h = double(grid.height()) / lineCount;
        int fullest = 1;
        for (const char c : cells) fullest = qMax(fullest, int(quint8(c)));
        const int gap = qMin(w, h) >= S(3) ? uiLine() : 0;
        for (int i = 0; i < cells.size(); ++i) {
            const int n = quint8(cells.at(i));
            const int x = grid.left() + int(i % columns * w), y = grid.top() + int(i / columns * h);
            const int x2 = grid.left() + int((i % columns + 1) * w), y2 = grid.top() + int((i / columns + 1) * h);
            QColor c = color(n ? keys::colors::CanJoinDownload : keys::colors::ListGrid);
            c.setAlpha(n ? 110 + 145 * n / fullest : 110);
            p.fillRect(QRect(x, y, qMax(1, x2 - x - gap), qMax(1, y2 - y - gap)), c);
        }
    }
    p.setPen(color(keys::colors::GraphText));
    int y = r.bottom() - textH + S(2);
    for (const QString &t : lines) {
        draw::text(&p, QRect(r.left() + S(5), y, r.width() - S(10), fm.height()), Qt::AlignLeft, fmt::elide(t, fm, r.width() - S(10)));
        y += fm.height();
    }
    QStringList tip = lines;
    if (!cells.isEmpty()) tip << QObject::tr("One square is %1 slots; the brighter, the more of them are used.").arg(fmt::number(slots_ / cells.size()));
    tip << QObject::tr("Every word of a shared file's name fills a slot. An ultrapeer passes a search on to you only when all its words are in the table.");
    hits << MapHit{QString(), QRectF(r), tip.join(QLatin1Char('\n'))};
}

NetworkView *createGnutellaView(NetworkTab *tab)
{
    return new GnutellaView(tab);
}

} // namespace mx::ui

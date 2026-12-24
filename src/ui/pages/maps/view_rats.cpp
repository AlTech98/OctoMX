// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Rats" of the Networks page (docs/designs/network-maps/rats.md): the linked peers by the time to their
// first result, what each one brought for the newest search, and the columns of the list.
#include "ui/pages/maps/network_view.h"

#include <QtCore/QDateTime>
#include <QtCore/QTimer>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainter>
#include <QtWidgets/QMenu>

#include <algorithm>
#include <cmath>
#include <limits>

#include "mx/maps/rats_map.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/widgets.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_draw.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/networks/network_tab.h"

namespace mx::ui {

namespace {

using mapdraw::Shape;
namespace colors = keys::colors;

struct Look {
    QString colorKey;
    Shape shape;
};
Look lookOf(int state)
{
    switch (state) {
    case ratsmap::GaveResults: return {QString(colors::Available), Shape::Full};
    case ratsmap::NothingNew: return {QString(colors::TransferComplete), Shape::SquareRing};
    case ratsmap::Waiting: return {QString(colors::TransferConnecting), Shape::Ring};
    case ratsmap::GaveNothing: return {QString(colors::InactiveText), Shape::Ring};
    default: return {QString(colors::InactiveText), Shape::SquareRing};
    }
}

int count(const QVariantMap &extra, const QString &key) { return extra.value(key).toInt(); }

QString shortId(const QString &id, int length) { return shownAddress(id.left(length)); }

// how far out a time lies: 0 = you, 1 = the edge. Doubling the time is always the same way; fixed, so that a peer does
// not move because another one is slower
constexpr double kNearestMs = 125, kSlowestMs = 8000;
double distanceOf(int ms)
{
    const double steps = std::log2(qBound(kNearestMs, double(ms), kSlowestMs) / kNearestMs);
    return 0.16 + 0.68 * steps / std::log2(kSlowestMs / kNearestMs);
}

} // namespace

class RatsView : public NetworkView {
    Q_OBJECT
public:
    using NetworkView::NetworkView;

    QList<RowColumn> columns() const override;
    QWidget *createPanes(QWidget *parent) override;
    void showMap(const NetworkMap &map, const MapHistory &history) override;
    void showMessage(const QString &text) override
    {
        m_off = !text.isEmpty();
        NetworkView::showMessage(text);
    }
    QString headerWords(const NetworkMap &map) const override;
    void extendMenu(QMenu *menu, const QList<NetRow> &rows) override;

private:
    static QString milliseconds(int ms)
    {
        //: Networks page, Rats: a time in milliseconds
        return tr("%1 ms").arg(fmt::number(ms));
    }
    static QString openedWords(const MapNode &n)
    {
        //: Networks page, Rats: who opened the link to this peer: the peer, or we
        return n.inbound ? tr("they called") : tr("you called");
    }
    static QString linkWords(const QString &transport)
    {
        return transport == QLatin1String("relay") ? tr("relayed") : transport.toUpper();
    }
    static QString addressWords(const MapNode &n)
    {
        return n.address.isEmpty() && n.transport == QLatin1String("relay") ? tr("through another user") : shownAddress(n.address);
    }
    static QString stateWords(int state);
    static QString resultWords(int state, int fresh, const QVariantMap &extra);
    static QString lastSearchWords(const MapNode &n) { return resultWords(n.state, count(n.extra, ratsmap::kNew), n.extra); }
    static QString nodeTip(const MapNode &n);
    QString youTip() const;
    void drawPeers(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void drawAnswers(QPainter &p, const QRect &r, QList<MapHit> &hits) const;

    NetworkMap m_map;
    bool m_off = false;
    MapCanvas *m_peers = nullptr, *m_answers = nullptr;
    MapPane *m_peersPane = nullptr, *m_answersPane = nullptr;
};

// ------------------------------------------------------------------------------------------- words

QString RatsView::stateWords(int state)
{
    switch (state) {
    //: Networks page, Rats: what a peer did for the last search
    case ratsmap::GaveResults: return tr("gave results");
    //: Networks page, Rats: a peer brought only torrents another peer had brought already
    case ratsmap::NothingNew: return tr("nothing new");
    //: Networks page, Rats: a peer was asked, no result came until now
    case ratsmap::Waiting: return tr("nothing yet");
    //: Networks page, Rats: the search is over and this peer sent no result
    case ratsmap::GaveNothing: return tr("gave nothing");
    //: Networks page, Rats: a peer that got no search yet
    default: return tr("not asked");
    }
}

QString RatsView::resultWords(int state, int fresh, const QVariantMap &extra)
{
    const int repeated = count(extra, ratsmap::kRepeated), over = count(extra, ratsmap::kOverLimit);
    if (state != ratsmap::GaveResults && state != ratsmap::NothingNew) return stateWords(state);
    //: Networks page, Rats: torrents a peer brought: %1 nobody had brought before, %2 another peer had brought already
    const QString words = state == ratsmap::NothingNew ? tr("nothing new, %1 repeated").arg(fmt::number(repeated))
                                                       : tr("%1 new, %2 repeated").arg(fmt::number(fresh), fmt::number(repeated));
    //: Networks page, Rats: %1: "3 new, 5 repeated"; %2: results left out because the search had its maximum
    return over > 0 ? tr("%1, %2 above the maximum").arg(words, fmt::number(over)) : words;
}

QString RatsView::nodeTip(const MapNode &n)
{
    QStringList l{shortId(n.id, 12)};
    if (!n.name.isEmpty()) l << n.name;
    const QString address = addressWords(n);
    if (!address.isEmpty()) l << address;
    l << (n.transport.isEmpty() ? openedWords(n) : openedWords(n) + QStringLiteral(", ") + linkWords(n.transport));
    const QVariant files = n.extra.value(ratsmap::kFiles);
    if (n.size >= 0)
        l << (files.isValid() ? tr("Says it has: torrents %1, files %2").arg(fmt::number(n.size), fmt::number(files.toLongLong()))
                              : tr("Says it has: torrents %1").arg(fmt::number(n.size)));
    else
        l << tr("Has not said how many torrents it has");
    l << tr("Last search: %1").arg(lastSearchWords(n));
    if (n.answerMs >= 0)
        l << tr("Time to the first result: %1 (average of the last searches it answered; its own search is part of it)").arg(milliseconds(n.answerMs));
    if (n.state == ratsmap::GaveNothing || n.state == ratsmap::Waiting)
        l << tr("A peer without results sends nothing, so slow and empty look the same.");
    return l.join(QLatin1Char('\n'));
}

QString RatsView::youTip() const
{
    QStringList l{tr("You")};
    const QVariant most = m_map.figures.value(ratsmap::kMaxLinks), dht = m_map.figures.value(ratsmap::kDhtNodes),
                   reach = m_map.figures.value(ratsmap::kReachable);
    const QString links = fmt::number(m_map.nodes.size() + m_map.nodesLeftOut);
    l << (most.isValid() ? tr("Linked peers: %1 (others are let in up to %2)").arg(links, fmt::number(most.toInt())) : tr("Linked peers: %1").arg(links));
    if (dht.isValid()) l << tr("DHT nodes: %1").arg(fmt::number(dht.toInt()));
    if (reach.isValid()) l << (reach.toBool() ? tr("Others can reach you: a peer opened its link to you.") : tr("Nobody has opened a link to you so far."));
    l << tr("OctoMX searches the indexes of others and has none of its own, so nobody finds anything at yours.");
    return l.join(QLatin1Char('\n'));
}

QString RatsView::headerWords(const NetworkMap &map) const
{
    QStringList l;
    const QVariant dht = map.figures.value(ratsmap::kDhtNodes);
    if (dht.isValid()) l << tr("DHT nodes: %1").arg(fmt::number(dht.toInt()));
    //: Networks page, Rats, in the line of the network's state: OctoMX searches others and has no index they could search
    l << tr("you offer no index");
    return l.join(QStringLiteral(", "));
}

// -------------------------------------------------------------------------------------------- list

QList<RowColumn> RatsView::columns() const
{
    QList<RowColumn> l;
    auto add = [&l](const QString &title, int width, bool right, std::function<QString(const NetRow &)> text, std::function<QVariant(const NetRow &)> sort = {}) {
        RowColumn c;
        c.title = title;
        c.width = width;
        c.right = right;
        c.text = std::move(text);
        c.sort = std::move(sort);
        c.color = [](const NetRow &r) { return r.hasNode ? color(lookOf(r.node.state).colorKey) : QColor(); };
        l << c;
    };
    add(tr("Peer"), 80, false, [](const NetRow &r) { return shortId(r.id, 12); }, [](const NetRow &r) { return QVariant(r.id); });
    add(tr("Program"), 102, false, [](const NetRow &r) { return r.hasNode ? r.node.name : r.server.ownName ? QString() : ServerModel::rowName(r); });
    add(tr("Address"), 118, false, [](const NetRow &r) { return r.hasNode ? addressWords(r.node) : ServerModel::rowAddress(r); });
    add(tr("Opened"), 64, false, [](const NetRow &r) { return r.hasNode ? openedWords(r.node) : QString(); });
    add(tr("Link"), 46, false, [](const NetRow &r) { return r.hasNode ? linkWords(r.node.transport) : QString(); });
    add(tr("Torrents"), 58, true, [](const NetRow &r) { return r.hasNode && r.node.size >= 0 ? fmt::number(r.node.size) : QString(); },
        [](const NetRow &r) { return QVariant(r.node.size); });
    add(tr("Files"), 64, true, [](const NetRow &r) {
            const QVariant f = r.node.extra.value(ratsmap::kFiles);
            return f.isValid() ? fmt::number(f.toLongLong()) : QString();
        }, [](const NetRow &r) { return QVariant(r.node.extra.value(ratsmap::kFiles, -1).toLongLong()); });
    //: Networks page, Rats: a column: the time from a search to the first result of this peer
    add(tr("First Result"), 70, true, [](const NetRow &r) { return r.node.answerMs >= 0 ? milliseconds(r.node.answerMs) : QString(); },
        [](const NetRow &r) { return QVariant(r.node.answerMs >= 0 ? r.node.answerMs : std::numeric_limits<int>::max()); });
    add(tr("Last Search"), 150, false, [](const NetRow &r) { return r.hasNode ? lastSearchWords(r.node) : QString(); },
        [](const NetRow &r) {
            const int fresh = count(r.node.extra, ratsmap::kNew), repeated = count(r.node.extra, ratsmap::kRepeated);
            return QVariant(fresh > 0 || repeated > 0 ? fresh * Q_INT64_C(1000000) + repeated : qint64(-r.node.state - 1));
        });
    l.last().fill = true;
    add(tr("Connected"), 66, true, [](const NetRow &r) {
            return r.node.since > 0 ? fmt::etaText(int(qMax<qint64>(0, QDateTime::currentMSecsSinceEpoch() - r.node.since) / 1000)) : QString();
        }, [](const NetRow &r) { return QVariant(-r.node.since); });
    return l;
}

void RatsView::extendMenu(QMenu *menu, const QList<NetRow> &rows)
{
    QStringList ids;
    for (const NetRow &r : rows) ids << r.id;
    QAction *copy = menu->addAction(tr("Copy ID"), this, [ids] { QGuiApplication::clipboard()->setText(ids.join(QLatin1Char('\n'))); });
    copy->setEnabled(!hideAddresses());
    selmenu::targets(copy, ids);
}

// ------------------------------------------------------------------------------------------- panes

QWidget *RatsView::createPanes(QWidget *parent)
{
    auto *split = new ProportionalSplitter(Qt::Horizontal, parent);
    split->setObjectName(QStringLiteral("networkPanes_rats"));
    m_peers = new MapCanvas;
    m_peers->setObjectName(QStringLiteral("mapRatsPeers"));
    m_peers->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { drawPeers(p, r, hits); });
    m_answers = new MapCanvas;
    m_answers->setObjectName(QStringLiteral("mapRatsAnswers"));
    m_answers->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { drawAnswers(p, r, hits); });
    m_peersPane = new MapPane(tr("Peers by time to the first result (size = torrents)"), m_peers);
    m_answersPane = new MapPane(tr("Results per peer"), m_answers);
    split->addWidget(m_peersPane);
    split->addWidget(m_answersPane);
    split->setStretchFactor(0, 2);
    split->setStretchFactor(1, 1);
    const QString key = keys::ui::splitterKey(split->objectName());
    if (!split->restoreState(core()->settings()->value(key).toByteArray())) split->setSizes({S(670), S(330)});
    connect(split, &QSplitter::splitterMoved, this, [this, split, key] { core()->settings()->setValue(key, split->saveState()); });
    addCanvas(m_peers);
    addCanvas(m_answers);
    // the times in the column Connected go on although nothing of the map changed
    auto *clock = new QTimer(this);
    clock->setInterval(30000);
    connect(clock, &QTimer::timeout, this, [this] {
        if (tab()->list()->isVisible() && !tab()->isPaused()) tab()->list()->viewport()->update();
    });
    clock->start();
    return split;
}

void RatsView::showMap(const NetworkMap &map, const MapHistory &)
{
    m_map = map;
    const bool searched = !map.runs.isEmpty();
    const bool running = searched && map.runs.first().ended == 0;
    // peers without a result: only one of these three words fits at a time
    const int silent = !searched ? ratsmap::NotAsked : running ? ratsmap::Waiting : ratsmap::GaveNothing;
    QList<LegendEntry> legend;
    for (const int state : {int(ratsmap::GaveResults), int(ratsmap::NothingNew), silent}) {
        const Look look = lookOf(state);
        legend << LegendEntry{look.colorKey, stateWords(state), look.shape};
    }
    legend << LegendEntry{QString(colors::CanJoinDownload), tr("they called")} << LegendEntry{QString(colors::TransferPaused), tr("relayed")};
    m_peersPane->setLegend(legend);
    if (searched) {
        const MapRun &run = map.runs.first();
        int repeated = 0;
        for (const MapStep &s : run.steps) repeated += count(s.extra, ratsmap::kRepeated);
        //: Networks page, Rats: %1: the words the user searched for
        m_answersPane->setCaption(tr("Results for \"%1\"").arg(run.subject));
        //: Networks page, Rats: the legend of a chart: %1 torrents nobody had brought before
        m_answersPane->setLegend({{QString(colors::Available), tr("new: %1").arg(fmt::number(run.results))},
                                  //: Networks page, Rats: the legend of a chart: %1 torrents another peer had brought already
                                  {QString(colors::TransferComplete), tr("repeated: %1").arg(fmt::number(repeated))}});
    } else {
        m_answersPane->setCaption(tr("Results per peer"));
        m_answersPane->setLegend({});
    }
    if (!m_off) {
        m_peers->setMessage(map.nodes.isEmpty() ? tr("No peer is linked yet.") : QString());
        m_answers->setMessage(!searched                         ? tr("Search for something: the map shows who answers.")
                              : map.runs.first().steps.isEmpty() ? tr("No peer was linked during the last search.")
                                                                 : QString());
    }
    m_peers->refresh();
    m_answers->refresh();
}

// you in the middle, each peer on its own angle, the slower the further out; without a time, and after a search that
// brought nothing from it, on the edge
void RatsView::drawPeers(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const QFontMetrics fm(p.font());
    const double smallest = S(7), largest = qBound(double(S(12)), qMin(r.width(), r.height()) / 7.0, double(S(38)));
    const QPointF you = QRectF(r).center();
    const double rx = r.width() / 2.0 - largest / 2 - S(6), ry = r.height() / 2.0 - largest / 2 - S(4);
    if (rx < S(20) || ry < S(12)) return;

    // the rings
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(color(colors::ListGrid), uiLine(), Qt::DotLine));
    const int rings[] = {250, 500, 1000, 2000, 4000};
    for (const int ms : rings) p.drawEllipse(you, rx * distanceOf(ms), ry * distanceOf(ms));
    p.setPen(QPen(color(colors::ListGrid), uiLine()));
    p.drawEllipse(you, rx, ry);
    p.restore();

    // one unit for all dots: a wild claim is no larger than the largest dot, and does not make the others tiny
    // (counted in thousands: most peers know some thousand torrents at least, and the logarithm needs the room)
    constexpr qint64 kThousand = 1000, kMany = 10000000 / kThousand;
    struct Dot {
        const MapNode *node;
        QPointF at;
        double size;
    };
    QList<Dot> dots;
    for (const MapNode &n : m_map.nodes) {
        const bool edge = n.answerMs < 0 || n.state == ratsmap::GaveNothing;
        const double angle = mapdraw::angleOf(n.place, n.id), d = edge ? 1.0 : distanceOf(n.answerMs);
        dots << Dot{&n, you + QPointF(std::cos(angle) * rx * d, std::sin(angle) * ry * d), mapdraw::sizeOf(n.size / kThousand, kMany, smallest, largest)};
    }
    // the largest first, so that a small one is never hidden behind it
    std::stable_sort(dots.begin(), dots.end(), [](const Dot &a, const Dot &b) { return a.size > b.size; });

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    for (const Dot &d : std::as_const(dots)) {
        const bool relayed = d.node->transport == QLatin1String("relay");
        const QColor c = color(relayed ? QString(colors::TransferPaused) : d.node->inbound ? QString(colors::CanJoinDownload) : QString(colors::InactiveText));
        p.setPen(QPen(c, uiLine(), relayed ? Qt::DotLine : Qt::SolidLine));
        p.drawLine(you, d.at);
    }
    p.restore();

    mapdraw::Labels labels(&p, r);
    for (const Dot &d : std::as_const(dots)) {
        const Look look = lookOf(d.node->state);
        if (look.shape != Shape::Full)   // no line shows through a ring
            mapdraw::dot(&p, d.at, d.size, color(colors::GraphBackground), look.shape == Shape::Ring ? Shape::Full : Shape::Square);
        const QRectF area = mapdraw::dot(&p, d.at, d.size, color(look.colorKey), look.shape);
        hits << MapHit{d.node->id, area, nodeTip(*d.node)};
        labels.block(area);
    }
    const QRectF me = mapdraw::dot(&p, you, S(11), color(colors::TransferConnecting));
    hits << MapHit{QString(), me, youTip()};
    labels.block(me);
    labels.put(me, tr("You"), color(colors::TransferConnecting));

    // the times, downwards from the middle, as many as have room; then the peers, the largest first
    double last = you.y() + me.height() / 2 + fm.height();
    for (const int ms : rings) {
        const double y = you.y() + ry * distanceOf(ms);
        if (y - fm.height() / 2.0 < last) continue;
        //: Networks page, Rats: a time in seconds
        const QString text = ms < 1000 ? milliseconds(ms) : tr("%1 s").arg(ms / 1000);
        const QRectF spot(you.x() - fm.horizontalAdvance(text) / 2.0, y - fm.height() / 2.0, fm.horizontalAdvance(text) + S(2), fm.height());
        bool free = true;
        for (const Dot &d : std::as_const(dots))
            free = free && !QRectF(d.at.x() - d.size / 2, d.at.y() - d.size / 2, d.size, d.size).intersects(spot);
        if (!free) continue;
        p.fillRect(spot, color(colors::GraphBackground));
        p.setPen(color(colors::InactiveText));
        draw::text(&p, spot.toAlignedRect(), Qt::AlignHCenter, text);
        labels.block(spot);
        last = spot.bottom();
    }
    for (const Dot &d : std::as_const(dots))
        labels.put(QRectF(d.at.x() - d.size / 2, d.at.y() - d.size / 2, d.size, d.size), shortId(d.node->id, 6), color(colors::GraphText));
}

void RatsView::drawAnswers(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    if (m_map.runs.isEmpty()) return;
    const MapRun &run = m_map.runs.first();
    QList<const MapStep *> steps;
    for (const MapStep &s : run.steps) steps << &s;
    std::stable_sort(steps.begin(), steps.end(), [](const MapStep *a, const MapStep *b) {
        const int ra = count(a->extra, ratsmap::kRepeated), rb = count(b->extra, ratsmap::kRepeated);
        return a->results != b->results ? a->results > b->results : ra != rb ? ra > rb : a->answered > 0 && b->answered == 0;
    });
    QList<mapdraw::Bar> rows;
    for (const MapStep *s : std::as_const(steps)) {
        mapdraw::Bar b;
        b.id = s->node;
        b.label = shortId(s->node, 6);
        b.values = {s->results, count(s->extra, ratsmap::kRepeated)};
        b.colorKeys = {QString(colors::Available), QString(colors::TransferComplete)};
        b.openEnd = count(s->extra, ratsmap::kOverLimit) > 0;
        QStringList tip{shortId(s->node, 12), resultWords(s->state, s->results, s->extra)};
        if (s->answered > 0) tip << tr("First result after %1").arg(milliseconds(int(s->answered - s->asked)));
        b.tip = tip.join(QLatin1Char('\n'));
        rows << b;
    }
    mapdraw::bars(&p, r, rows, false, &hits);
}

NetworkView *createRatsView(NetworkTab *tab)
{
    return new RatsView(tab);
}

} // namespace mx::ui

#include "view_rats.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Ed3k" of the Networks page (docs/designs/network-maps/ed3k.md): the open connections by what they are
// for, the routing table, how far the user's files are published, and the list of the connections.
#include "ui/pages/maps/network_view.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QElapsedTimer>
#include <QtCore/QHash>
#include <QtCore/QTimer>
#include <QtGui/QPainter>

#include <algorithm>
#include <cmath>
#include <limits>

#include "mx/maps/ed3k_map.h"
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
using mapdraw::Shape;
namespace m = ed3kmap;

constexpr int kBucket = 10;          // contacts of one distance the table keeps (Protocol.md 10.2)

class Ed3kView : public NetworkView {
    Q_DECLARE_TR_FUNCTIONS(mx::ui::Ed3kView)
public:
    explicit Ed3kView(NetworkTab *tab) : NetworkView(tab)
    {
        // "open for" grows while nothing changes: the list and the tool tips are written again now and then
        m_ages.setInterval(30000);
        connect(&m_ages, &QTimer::timeout, this, [this] {
            if (!this->tab()->isVisible() || this->tab()->isPaused()) return;
            this->tab()->list()->viewport()->update();
            redraw();
        });
        m_ages.start();
    }

    QList<RowColumn> columns() const override
    {
        const auto column = [](const QString &title, int width, std::function<QString(const NetRow &)> text) {
            RowColumn c;
            c.title = title;
            c.width = width;
            c.text = std::move(text);
            c.color = [](const NetRow &r) { return isOpen(r) ? color(kindColor(r.node.kind)) : QColor(); };
            return c;
        };
        QList<RowColumn> l;
        l << column(tr("ID"), 92, [](const NetRow &r) { return shownAddress(r.id.left(12)); });
        l << column(tr("Program"), 110, [](const NetRow &r) { return r.node.name; });
        l << column(QObject::tr("Address"), 142, &ServerModel::rowAddress);
        l << column(tr("Role"), 82, [](const NetRow &r) { return isOpen(r) ? kindText(r.node.kind) : tr("Added node"); });
        l << column(tr("What for"), 260, [this](const NetRow &r) { return whatFor(r); });
        l.last().fill = true;
        l << column(tr("Ping"), 58, [](const NetRow &r) { return pingText(r.node.answerMs); });
        l.last().right = true;
        l.last().sort = [](const NetRow &r) { return r.node.answerMs < 0 ? std::numeric_limits<int>::max() : r.node.answerMs; };
        l << column(tr("Open for"), 78, [this](const NetRow &r) { return isOpen(r) ? openFor(r.node) : QString(); });
        l.last().right = true;
        l.last().sort = [](const NetRow &r) { return isOpen(r) ? -r.node.since : std::numeric_limits<qint64>::min(); };
        return l;
    }

    bool nodeHasRow(const MapNode &n) const override { return n.extra.value(m::Open).toBool(); }

    QWidget *createPanes(QWidget *parent) override
    {
        auto *across = new ProportionalSplitter(Qt::Horizontal, parent);
        m_links = new MapCanvas;
        m_links->setObjectName(QStringLiteral("mapEd3kConnections"));
        m_links->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { paintLinks(p, r, h); });
        m_linksPane = new MapPane(tr("Open connections by what they are for"), m_links, across);
        auto *right = new ProportionalSplitter(Qt::Vertical, across);
        m_table = new MapCanvas;
        m_table->setObjectName(QStringLiteral("mapEd3kTable"));
        m_table->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { paintTable(p, r, h); });
        m_tablePane = new MapPane(tr("Routing table, by bits shared"), m_table, right);
        m_tablePane->setLegend({{keys::colors::Available, tr("checked"), Shape::Square},
                                {keys::colors::TransferConnecting, tr("check due"), Shape::SquareRing},
                                {keys::colors::TransferError, tr("failed"), Shape::Full}});
        m_files = new MapCanvas;
        m_files->setObjectName(QStringLiteral("mapEd3kFiles"));
        m_files->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { paintFiles(p, r, h); });
        m_filesPane = new MapPane(tr("Your files on the network"), m_files, right);
        m_filesPane->setLegend({{keys::colors::Available, tr("done"), Shape::Square},
                                {keys::colors::TransferConnecting, tr("waiting"), Shape::Square},
                                {keys::colors::TransferError, tr("failed"), Shape::Square},
                                {keys::colors::TransferRemoteQueued, tr("no room"), Shape::Square}});
        right->addWidget(m_tablePane);
        right->addWidget(m_filesPane);
        right->setSizes({S(150), S(150)});
        across->addWidget(m_linksPane);
        across->addWidget(right);
        across->setSizes({S(600), S(400)});
        addCanvas(m_links);
        addCanvas(m_table);
        addCanvas(m_files, false);
        return across;
    }

    void showMap(const NetworkMap &map, const MapHistory &) override
    {
        m_map = map;
        m_age.start();
        m_open.clear();
        m_relayNo.clear();
        for (int i = 0; i < map.nodes.size(); ++i)
            if (nodeHasRow(map.nodes.at(i))) m_open << i;
        // "relay 1" is the one that has held a place longest (the map has them in this order)
        for (const int i : std::as_const(m_open))
            if (map.nodes.at(i).kind == m::Relay) m_relayNo.insert(map.nodes.at(i).id, int(m_relayNo.size()) + 1);
        placeNodes();
        const QString caption = tr("Open connections by what they are for");
        m_linksPane->setCaption(map.nodesLeftOut == 0 ? caption
                                                      : caption + QStringLiteral(" (") + tr("%1 of %2 shown").arg(fmt::number(map.nodes.size()),
                                                            fmt::number(map.nodes.size() + map.nodesLeftOut)) + QLatin1Char(')'));
        setLinksLegend();
        if (map.figures.isEmpty()) {                            // the network does not run; a message of the tab stays
            for (MapCanvas *c : {m_links, m_table, m_files})
                if (c->message().isEmpty()) c->setMessage(QObject::tr("Not connected"));
        } else {
            m_table->setMessage(tableSize() ? QString() : tr("No node is known yet."));
            m_files->setMessage(figure(m::FilesRead) + figure(m::FilesWaiting) > 0 || map.figures.value(m::Serves).toBool()
                                    ? QString() : tr("You share no files on ed3k."));
        }
        redraw();
    }

    QString headerWords(const NetworkMap &map) const override
    {
        const int reach = map.figures.value(m::ReachNow).toInt();
        if (reach == m::ReachUnknown) return {};
        if (reach == m::ReachOpen) return tr("others can reach you");
        int relays = 0;
        for (const MapNode &n : map.nodes) relays += n.kind == m::Relay;
        if (relays) return tr("reached through %n relay(s)", nullptr, relays);
        return map.figures.value(m::Reachable).toBool() ? tr("no relay yet") : tr("others cannot reach you");
    }

private:
    static bool isOpen(const NetRow &r) { return r.hasNode && r.node.extra.value(m::Open).toBool(); }
    int figure(QLatin1StringView key) const { return m_map.figures.value(key).toInt(); }
    int tableSize() const
    {
        return int(std::count_if(m_map.nodes.cbegin(), m_map.nodes.cend(), [](const MapNode &n) { return n.state != m::NotInTable; }));
    }

    // ------------------------------------------------------------------------------------------ words
    static QString kindColor(int kind)
    {
        switch (kind) {
        case m::Relay:
        case m::Leaf: return keys::colors::SlotOne;
        case m::IndexNode: return keys::colors::TransferRemoteQueued;
        case m::User: return keys::colors::Available;
        case m::Router: return keys::colors::TransferComplete;
        default: return keys::colors::InactiveText;
        }
    }
    static QString kindText(int kind)
    {
        switch (kind) {
        case m::Relay: return tr("Relay");
        case m::IndexNode: return tr("Index node");
        case m::User: return tr("User");
        case m::Leaf: return tr("Relayed user");
        case m::Router: return tr("Node");
        default: return tr("Visitor");
        }
    }
    static QString pingText(int ms) { return ms < 0 ? QString() : tr("%1 ms").arg(fmt::number(ms)); }
    QString openFor(const MapNode &n) const
    {
        // since the map was read, not since 1970: the demo's clock stands still
        return n.since > 0 ? fmt::etaText(int(qMax<qint64>(0, m_map.taken + (m_age.isValid() ? m_age.elapsed() : 0) - n.since) / 1000)) : QString();
    }
    QString introducedBy(const MapNode &n) const
    {
        if (n.via.isEmpty()) return {};
        const int no = m_relayNo.value(n.via);
        return no ? tr("introduced by relay %1").arg(no) : tr("introduced by a relay of its own");
    }
    QString whatFor(const NetRow &r) const { return isOpen(r) ? whatFor(r.node) : tr("added by you, not connected"); }
    QString whatFor(const MapNode &n) const
    {
        const int roles = n.extra.value(m::Roles).toInt();
        const auto file = [](const QString &name) { return name.isEmpty() ? tr("a file") : name; };
        QStringList l;
        if (roles & m::RoleRelay) l << tr("holds a place for you");
        if (roles & m::RoleIndex) l << tr("for searches and your records");
        const QStringList takes = n.extra.value(m::Downloads).toStringList(), waits = n.extra.value(m::WaitsFor).toStringList();
        //: ed3k, the list of connections. %1: file names
        for (const QString &f : takes) l << tr("you download %1").arg(file(f));
        for (const QString &f : waits) l << tr("you wait for %1").arg(file(f));
        if (n.extra.contains(m::Upload)) l << tr("downloads %1 from you").arg(file(n.extra.value(m::Upload).toString()));
        if (n.extra.contains(m::UploadWaits)) l << tr("waits for %1").arg(file(n.extra.value(m::UploadWaits).toString()));
        if (roles & m::RoleLeaf) l << tr("you hold a place for it");
        if (l.isEmpty()) l << (roles & m::RoleRouter ? tr("for lookups") : n.inbound ? tr("it connected to you") : tr("asked for nodes"));
        if (const QString by = introducedBy(n); !by.isEmpty()) l << by;
        return l.join(QStringLiteral(", "));
    }
    QString tipOf(const MapNode &n) const
    {
        const bool open = nodeHasRow(n);
        QStringList l;
        l << (n.name.isEmpty() ? kindText(n.kind) : kindText(n.kind) + QStringLiteral(": ") + n.name);
        l << tr("ID: %1").arg(shownAddress(n.id));
        if (!n.address.isEmpty()) l << tr("Address: %1").arg(shownAddress(n.address));
        if (open) {
            l << whatFor(n);
            l << (n.inbound ? tr("Open for %1, it connected to you").arg(openFor(n)) : tr("Open for %1, you connected to it").arg(openFor(n)));
            if (n.answerMs >= 0) l << tr("Answers in %1").arg(pingText(n.answerMs));
        }
        if (n.state != m::NotInTable) {
            const QString bits = tr("Routing table: %n bit(s) shared", nullptr, mapdraw::sharedBits(n.place));
            l << bits + QStringLiteral(", ") + (n.state == m::Checked ? tr("checked") : n.state == m::CheckDue ? tr("check due") : tr("the last check failed"));
        }
        return l.join(QLatin1Char('\n'));
    }

    // ------------------------------------------------------------------------------------ connections
    // Nodes above, relays at the left, index nodes at the right, users below. Where a node goes comes from its id; it
    // stays there while it is connected and is what it is. In units of the picture: -1 to 1 from its middle
    struct Spot { int kind = 0; QPointF at; };
    void placeNodes()
    {
        QHash<QString, Spot> spots;
        QList<int> fresh;
        for (const int i : std::as_const(m_open)) {
            const MapNode &n = m_map.nodes.at(i);
            const auto old = m_spots.constFind(n.id);
            if (old != m_spots.cend() && old->kind == n.kind) spots.insert(n.id, *old);
            else fresh << i;
        }
        const bool roomy = m_open.size() <= 150;                 // among more, dots meet anyway
        for (const int i : std::as_const(fresh)) {
            const MapNode &n = m_map.nodes.at(i);
            Spot best{n.kind, {}};
            double bestFree = -1;
            for (int salt = 0; salt < (roomy ? 16 : 1); ++salt) {
                const QPointF at = candidate(n, salt);
                double free = 1e9;
                if (roomy)
                    for (const Spot &s : std::as_const(spots)) {
                        const bool big = s.kind == m::Relay || s.kind == m::IndexNode || n.kind == m::Relay || n.kind == m::IndexNode;
                        const double dx = (s.at.x() - at.x()) * 330, dy = (s.at.y() - at.y()) * 170;
                        free = qMin(free, std::hypot(dx, dy) / (big ? 40 : 16));
                    }
                if (free <= bestFree) continue;
                bestFree = free;
                best.at = at;
                if (free >= 1) break;
            }
            spots.insert(n.id, best);
        }
        m_spots = spots;
    }
    static QPointF candidate(const MapNode &n, int salt)
    {
        // degrees from the right, against the clock; the distance from the middle
        double from = 25, to = 155, near = 0.55, far = 0.98;
        switch (n.kind) {
        case m::Router: break;
        case m::Relay: from = 172, to = 212, near = 0.62, far = 0.86; break;
        case m::IndexNode: from = -20, to = 14, near = 0.62, far = 0.86; break;
        default: from = 224, to = 332, near = 0.5, far = 0.96; break;
        }
        const QString seed = n.id + QLatin1Char('#') + QString::number(salt);
        const double a = (from + (to - from) * mapdraw::angleOf({}, seed) / (2 * M_PI)) * M_PI / 180;
        const double d = near + (far - near) * mapdraw::angleOf({}, seed + QLatin1Char('r')) / (2 * M_PI);
        return {std::cos(a) * d, -std::sin(a) * d};
    }

    void setLinksLegend()
    {
        QSet<int> kinds;
        bool introduced = false;
        for (const int i : std::as_const(m_open)) {
            const MapNode &n = m_map.nodes.at(i);
            kinds << n.kind;
            introduced = introduced || (n.kind == m::User && !n.via.isEmpty());
        }
        QList<LegendEntry> l{{kindColor(m::Router), tr("node"), Shape::Square},
                             {kindColor(m::Relay), tr("relay for you"), Shape::Square},
                             {kindColor(m::IndexNode), tr("index node"), Shape::Square},
                             {kindColor(m::User), tr("file transfer"), Shape::Full}};
        // the dotted line: the relay only brought both sides together, the file does not go through it
        if (introduced) l << LegendEntry{kindColor(m::User), tr("introduced by a relay"), Shape::Ring};
        if (kinds.contains(m::Leaf)) l << LegendEntry{kindColor(m::Leaf), tr("you are its relay"), Shape::SquareRing};
        if (kinds.contains(m::Other)) l << LegendEntry{kindColor(m::Other), tr("visitor"), Shape::Full};
        if (l.size() != m_linksPane->legend().size()
            || !std::equal(l.cbegin(), l.cend(), m_linksPane->legend().cbegin(), [](const LegendEntry &a, const LegendEntry &b) { return a.text == b.text; }))
            m_linksPane->setLegend(l);
    }

    void paintLinks(QPainter &p, const QRect &r, QList<MapHit> &hits)
    {
        const QPointF mid = QRectF(r).center();
        const double rx = r.width() / 2.0 - S(14), ry = r.height() / 2.0 - S(14);
        if (rx < S(30) || ry < S(24)) return;
        const auto at = [&](const QString &id) {
            const QPointF u = m_spots.value(id).at;
            return QPointF(mid.x() + u.x() * rx, mid.y() + u.y() * ry);
        };
        const auto line = [&](const QPointF &a, const QPointF &b, const QString &key, double width, Qt::PenStyle style) {
            QColor c = color(key);
            c.setAlphaF(0.6f);
            p.setPen(QPen(c, width, style));
            p.drawLine(a, b);
        };
        p.setRenderHint(QPainter::Antialiasing, true);
        for (const int i : std::as_const(m_open)) {
            const MapNode &n = m_map.nodes.at(i);
            const bool main = n.kind == m::Relay || n.kind == m::IndexNode;
            const bool byRelay = n.kind == m::User && m_relayNo.contains(n.via);
            line(byRelay ? at(n.via) : mid, at(n.id), kindColor(n.kind), main ? S(2) : uiLine(), byRelay ? Qt::DotLine : Qt::SolidLine);
        }
        const int reach = figure(m::ReachNow);
        const bool shut = reach == m::ReachClosed || reach == m::ReachNotConfirmed;
        const QRectF ring(mid.x() - S(40), mid.y() - S(24), S(80), S(48));
        if (shut) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(color(reach == m::ReachClosed ? keys::colors::TransferError : keys::colors::TransferConnecting), uiLine(), Qt::DashLine));
            p.drawEllipse(ring);
        }
        const bool many = m_open.size() > 300;
        mapdraw::Labels labels(&p, r.adjusted(S(2), S(2), -S(2), -S(2)));
        QList<QPair<QRectF, const MapNode *>> named;
        for (const int i : std::as_const(m_open)) {
            const MapNode &n = m_map.nodes.at(i);
            const bool main = n.kind == m::Relay || n.kind == m::IndexNode;
            const Shape shape = n.kind == m::User ? (n.via.isEmpty() ? Shape::Full : Shape::Ring)
                              : n.kind == m::Leaf ? Shape::SquareRing : n.kind == m::Other ? Shape::Full : Shape::Square;
            const QRectF a = mapdraw::dot(&p, at(n.id), main ? S(14) : many ? S(4) : S(8), color(kindColor(n.kind)), shape);
            hits << MapHit{n.id, a, tipOf(n)};
            labels.block(a);
            if (main) named << qMakePair(a, &n);
        }
        const QRectF you = mapdraw::dot(&p, mid, S(13), color(keys::colors::TransferConnecting));
        hits << MapHit{QString(), you, tipOfYou()};
        const QColor text = color(keys::colors::GraphText);
        labels.block(you);
        labels.put(you, m_map.figures.value(m::Serves).toBool() ? tr("You") : tr("You (leaf)"), text);
        if (shut)
            labels.put(ring, reach == m::ReachClosed ? tr("your router lets nobody in") : tr("nobody has come in from outside yet"),
                       color(reach == m::ReachClosed ? keys::colors::TransferError : keys::colors::TransferConnecting));
        for (const auto &x : std::as_const(named))
            labels.put(x.first, x.second->kind == m::Relay ? tr("relay %1").arg(m_relayNo.value(x.second->id)) : tr("index node"), text);
    }
    QString tipOfYou() const
    {
        QStringList l{tr("You")};
        l << tr("ID: %1").arg(shownAddress(m_map.figures.value(m::OwnId).toString()));
        if (const QString a = m_map.figures.value(m::OwnAddress).toString(); !a.isEmpty()) l << tr("Address: %1").arg(shownAddress(a));
        switch (figure(m::ReachNow)) {
        case m::ReachOpen: l << tr("Others can reach you."); break;
        case m::ReachClosed: l << tr("Your router lets nobody in. Others reach you through the relays."); break;
        case m::ReachNotConfirmed: l << tr("Nobody has come in from outside yet. Until then others reach you through the relays."); break;
        default: l << tr("Whether others can reach you is not known yet."); break;
        }
        return l.join(QLatin1Char('\n'));
    }

    // ---------------------------------------------------------------------------------- routing table
    void paintTable(QPainter &p, const QRect &r, QList<MapHit> &hits)
    {
        QMap<int, QList<const MapNode *>> buckets;
        for (const MapNode &n : std::as_const(m_map.nodes))
            if (n.state != m::NotInTable) buckets[mapdraw::sharedBits(n.place)] << &n;
        const QFontMetrics fm(p.font());
        const int columns = qMax(14, buckets.isEmpty() ? 0 : buckets.lastKey() + 1);
        const int left = r.left() + S(8) + fm.horizontalAdvance(QString::number(kBucket)), bottom = r.bottom() - S(3) - fm.height();
        const double w = double(r.right() - S(6) - left) / columns, h = double(bottom - r.top() - S(6)) / kBucket;
        if (w < 2 || h < 2) return;
        const double gapX = w >= S(6) ? S(2) : 0, gapY = h >= S(5) ? S(2) : uiLine();
        p.setPen(color(keys::colors::GraphText));
        const auto number = [&](int n, const QRect &at, int align) { draw::text(&p, at, align, QString::number(n)); };
        number(kBucket, QRect(r.left(), int(bottom - kBucket * h), left - r.left() - S(4), int(qMax<double>(h, fm.height()))), Qt::AlignRight);
        number(1, QRect(r.left(), int(bottom - qMax<double>(h, fm.height())), left - r.left() - S(4), int(qMax<double>(h, fm.height()))), Qt::AlignRight);
        const int every = qMax(1, int(std::ceil((fm.horizontalAdvance(QStringLiteral("00")) + S(3)) / w)));
        for (int c = 0; c < columns; ++c) {
            if (c % every == 0) {
                p.setPen(color(keys::colors::GraphText));
                number(c, QRect(int(left + c * w - w), bottom + S(1), int(3 * w), fm.height()), Qt::AlignHCenter);
            }
            QList<const MapNode *> l = buckets.value(c);
            std::sort(l.begin(), l.end(), [](const MapNode *a, const MapNode *b) { return a->state != b->state ? a->state < b->state : a->id < b->id; });
            for (int k = 0; k < qMax(kBucket, int(l.size())); ++k) {
                const QRectF cell(left + c * w + gapX / 2, bottom - (k + 1) * h + gapY / 2, w - gapX, h - gapY);
                if (k >= l.size()) {
                    p.setBrush(Qt::NoBrush);
                    p.setPen(QPen(color(keys::colors::ListGrid), uiLine()));
                    p.drawRect(cell.toRect());
                    continue;
                }
                const MapNode &n = *l.at(k);
                if (n.state == m::Checked) {
                    p.fillRect(cell, color(keys::colors::Available));
                } else if (n.state == m::CheckDue) {
                    const double pen = qBound<double>(uiLine(), h / 5, S(2));
                    p.setBrush(Qt::NoBrush);
                    p.setPen(QPen(color(keys::colors::TransferConnecting), pen));
                    p.drawRect(cell.adjusted(pen / 2, pen / 2, -pen / 2, -pen / 2));
                } else {
                    mapdraw::dot(&p, cell.center(), qMin(cell.width(), cell.height()), color(keys::colors::TransferError));
                }
                hits << MapHit{nodeHasRow(n) ? n.id : QString(), cell, tipOf(n)};   // only open connections have a row
            }
        }
    }

    // ------------------------------------------------------------------------------------------ files
    void paintFiles(QPainter &p, const QRect &r, QList<MapHit> &hits)
    {
        struct Part { int n; QString key, words; };
        struct Row { QString label, why; QList<Part> parts; };
        const auto done = [](int n) { return Part{n, keys::colors::Available, tr("%1 done").arg(fmt::number(n))}; };
        const auto waiting = [](int n) { return Part{n, keys::colors::TransferConnecting, tr("%1 waiting").arg(fmt::number(n))}; };
        const auto failed = [](int n) { return Part{n, keys::colors::TransferError, tr("%1 failed").arg(fmt::number(n))}; };
        const bool canStore = m_map.figures.value(m::CanStore).toBool();
        const QString few = canStore ? QString() : tr("too few nodes are known yet");
        QList<Row> rows;
        if (figure(m::FilesRead) + figure(m::FilesWaiting) > 0) {
            rows << Row{tr("Files read"), {}, {done(figure(m::FilesRead)), waiting(figure(m::FilesWaiting))}};
            rows << Row{tr("Where they are"), m_map.figures.value(m::Reachable).toBool() ? few : tr("others cannot reach you"),
                        {done(figure(m::PlacesDone)), waiting(figure(m::PlacesWaiting)), failed(figure(m::PlacesFailed))}};
            const int full = figure(m::WordsFull);
            rows << Row{tr("Words of names"), few,
                        {done(figure(m::WordsDone)), waiting(figure(m::WordsWaiting)), failed(figure(m::WordsFailed)),
                         Part{full, keys::colors::TransferRemoteQueued, tr("%1 no room").arg(fmt::number(full))}}};
        }
        QList<QPair<QString, QString>> work;
        if (m_map.figures.value(m::Serves).toBool())
            work = {{tr("Records kept for others"), fmt::number(figure(m::Records))},
                    {tr("Users relayed"), tr("%1 of %2").arg(fmt::number(figure(m::Relayed)), fmt::number(figure(m::RelaySlots)))},
                    {tr("Answers in the last minute"), fmt::number(figure(m::Answers))}};
        const QFontMetrics fm(p.font());
        const int text = fm.height(), barLeast = S(6);
        int y = r.top() + S(4);
        const int room = r.height() - S(8) - int(work.size()) * text;
        const int pitch = rows.isEmpty() ? 0 : qMin(S(40), room / int(rows.size()));
        const bool words = pitch >= barLeast + text + S(4);      // the numbers under the bar; the tool tip has them always
        int labelW = 0;
        for (const Row &row : std::as_const(rows)) labelW = qMax(labelW, fm.horizontalAdvance(row.label));
        labelW = qMin(labelW, r.width() * 2 / 5);
        const int left = r.left() + S(6) + labelW + S(6), width = r.right() - S(6) - left;
        for (const Row &row : std::as_const(rows)) {
            if (pitch < barLeast + S(2) || width < S(20)) break;
            int sum = 0;
            QStringList said;
            for (const Part &x : row.parts) {
                sum += x.n;
                if (x.n > 0) said << x.words;
            }
            const QString line = said.join(QStringLiteral(", ")) + (row.why.isEmpty() || said.isEmpty() ? QString() : QStringLiteral(": ") + row.why);
            const int barH = words ? qMin(S(13), pitch - text - S(4)) : qMin(S(13), pitch - S(2));
            const int lineH = qMax(barH, text);
            p.setPen(color(keys::colors::GraphText));
            draw::text(&p, QRect(r.left() + S(6), y + (barH - lineH) / 2, labelW, lineH), Qt::AlignRight, fmt::elide(row.label, fm, labelW));
            int x = left;
            qint64 upTo = 0;
            for (const Part &part : row.parts) {
                if (part.n <= 0) continue;
                upTo += part.n;
                const int end = left + int(upTo * width / qMax(1, sum));
                // one word that failed among thousands is still seen
                p.fillRect(QRect(qMin(x, left + width - S(2)), y, qMax(S(2), end - x), barH), color(part.key));
                x = qMax(end, x);
            }
            if (words) {
                p.setPen(color(keys::colors::InactiveText));
                draw::text(&p, QRect(left, y + barH + S(1), width, text), Qt::AlignLeft, fmt::elide(line, fm, width));
            }
            hits << MapHit{QString(), QRectF(r.left(), y, r.width(), pitch), row.label + QLatin1Char('\n') + line};
            y += pitch;
        }
        p.setPen(color(keys::colors::GraphText));
        for (const auto &w : std::as_const(work)) {
            if (y + text > r.bottom()) break;
            draw::text(&p, QRect(r.left() + S(6), y, r.width() - S(12), text), Qt::AlignLeft, w.first);
            draw::text(&p, QRect(r.left() + S(6), y, r.width() - S(12), text), Qt::AlignRight, w.second);
            y += text;
        }
    }

    MapCanvas *m_links = nullptr, *m_table = nullptr, *m_files = nullptr;
    MapPane *m_linksPane = nullptr, *m_tablePane = nullptr, *m_filesPane = nullptr;
    NetworkMap m_map;
    QElapsedTimer m_age;                       // since m_map came
    QList<int> m_open;                         // the nodes with a connection, by their place in m_map
    QHash<QString, int> m_relayNo;
    QHash<QString, Spot> m_spots;
    QTimer m_ages;
};
} // namespace

NetworkView *createEd3kView(NetworkTab *tab) { return new Ed3kView(tab); }

} // namespace mx::ui

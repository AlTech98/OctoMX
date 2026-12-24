// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "BitTorrent" of the Networks page (docs/designs/network-maps/bittorrent.md): the nodes of the DHT by
// their ID, the buckets of the routing table, the lookups that run now and the messages of the last hour. The list has the
// bootstrap routers, what the user added (nodes, and trackers, which are not drawn) and the nodes of the table.
#include "ui/pages/maps/network_view.h"

#include <QtCore/QAbstractTableModel>
#include <QtCore/QSortFilterProxyModel>
#include <QtCore/QtEndian>
#include <QtGui/QAction>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainter>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QMenu>
#include <QtWidgets/QSplitter>

#include <algorithm>
#include <climits>
#include <cmath>

#include "mx/maps/bittorrent_map.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/fit_need.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/widgets.h"
#include "ui/models/roles.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_draw.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/networks/network_tab.h"

namespace mx::ui {

namespace {
constexpr qint64 kOldMs = 15 * 60 * 1000;

// colours: a node the map has seen for a while, one that is newer, what a lookup looks for
const QString &oldKey() { static const QString k(keys::colors::Available); return k; }
const QString &newKey() { static const QString k(keys::colors::TransferConnecting); return k; }
const QString &targetKey() { static const QString k(keys::colors::CanJoinDownload); return k; }
const QString &spareKey() { static const QString k(keys::colors::TransferComplete); return k; }

struct MessageKind { const QString &in, &out; QString colorKey; };
const QList<MessageKind> &messageKinds()   // the order of the legend
{
    static const QString none;
    static const QList<MessageKind> l{
        {btmap::kFindPeersIn, btmap::kFindPeersOut, keys::colors::Available},
        {btmap::kFindNodeIn, none, keys::colors::TransferComplete},   // libtorrent sends "find peers" instead
        {btmap::kAnnounceIn, btmap::kAnnounceOut, keys::colors::TransferConnecting},
        {btmap::kPingIn, btmap::kPingOut, keys::colors::InactiveText},
    };
    return l;
}

QString idText(const QByteArray &id) { return shownAddress(QString::fromLatin1(id.toHex()).toUpper()); }

QByteArray distance8(const QByteArray &a, const QByteArray &b)
{
    QByteArray d(8, '\0');
    for (int i = 0; i < 8 && i < a.size() && i < b.size(); ++i)
        d[i] = char(a.at(i) ^ b.at(i));
    return d;
}

// how close an ID is, as a number that grows with every shared bit: between two whole numbers it is told apart by the
// bits that follow, so a closer node is always drawn closer to the middle
double depthOf(const QByteArray &place)
{
    if (place.size() < 8) return 0;
    const quint64 d = qFromBigEndian<quint64>(place.constData());
    return d == 0 ? 64.0 : 64.0 - std::log2(double(d));
}

// the lookups that run now
struct LookupRow {
    QString id;
    int number = 0, kind = 0;
    QString what;
    bool ours = false;
    int waiting = 0, answers = 0, timeouts = 0, left = 0;
    bool operator==(const LookupRow &o) const
    {
        return id == o.id && number == o.number && kind == o.kind && what == o.what && ours == o.ours && waiting == o.waiting
            && answers == o.answers && timeouts == o.timeouts && left == o.left;
    }
};

class LookupModel : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;
    enum { No, Kind, For, Waiting, Answers, Timeouts, Left, Columns };
    void setRows(const QList<LookupRow> &rows)
    {
        bool same = rows.size() == m_rows.size();
        for (int i = 0; same && i < rows.size(); ++i) same = rows.at(i).id == m_rows.at(i).id;
        if (!same) {
            beginResetModel();
            m_rows = rows;
            endResetModel();
            return;
        }
        for (int i = 0; i < rows.size(); ++i) {
            if (rows.at(i) == m_rows.at(i)) continue;
            m_rows[i] = rows.at(i);
            emit dataChanged(index(i, 0), index(i, Columns - 1));
        }
    }
    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : int(m_rows.size()); }
    int columnCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : Columns; }
    static QString kindText(int kind)
    {
        //: Networks page, BitTorrent, the list of DHT lookups: looks for the computers that have a torrent
        return kind == btmap::FindPeers ? QObject::tr("Find peers")
             //: Networks page, BitTorrent, the list of DHT lookups: looks for nodes near the own ID
             : kind == btmap::Refresh ? QObject::tr("Refresh")
                                      : QObject::tr("Other");
    }
    QVariant headerData(int s, Qt::Orientation o, int role) const override
    {
        if (o != Qt::Horizontal) return {};
        if (role == Qt::TextAlignmentRole) return int((s >= Waiting ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
        if (role != Qt::DisplayRole) return {};
        switch (s) {
        //: Networks page, the list of lookups: the number a lookup has in the picture
        case No: return QObject::tr("No.");
        case Kind: return QObject::tr("Kind");
        //: Networks page, the list of lookups: what it looks for (a torrent)
        case For: return QObject::tr("For");
        //: Networks page, the list of lookups: nodes that were asked and have not answered yet
        case Waiting: return QObject::tr("Waiting");
        case Answers: return QObject::tr("Answers");
        case Timeouts: return QObject::tr("Timeouts");
        //: Networks page, the list of lookups: nodes that can still be asked
        case Left: return QObject::tr("Left");
        default: return {};
        }
    }
    QVariant data(const QModelIndex &i, int role) const override
    {
        if (!i.isValid() || i.row() >= m_rows.size()) return {};
        const LookupRow &r = m_rows.at(i.row());
        const int numbers[] = {r.number, 0, 0, r.waiting, r.answers, r.timeouts, r.left};
        const bool number = i.column() != Kind && i.column() != For;
        switch (role) {
        case Qt::DisplayRole: return number ? fmt::number(numbers[i.column()]) : oneLine(i.column() == Kind ? kindText(r.kind) : r.what);
        case SortRole: return number ? QVariant(numbers[i.column()]) : QVariant(data(i, Qt::DisplayRole).toString().toCaseFolded());
        case Qt::TextAlignmentRole: return int((i.column() >= Waiting ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
        case Qt::ForegroundRole: return color(r.ours ? oldKey() : QString(keys::colors::ListText));
        case IdRole: return r.id;
        default: return {};
        }
    }

private:
    QList<LookupRow> m_rows;
};

// Two halves by their share of the room (per mille). A QSplitter that gets its sizes before it is laid out has no room
// yet: it squeezes them to the smallest ones and keeps that proportion.
class PaneSplitter : public QSplitter {
public:
    using QSplitter::QSplitter;
    void setShare(int perMille) { m_share = perMille; apply(); }
    int takeShare()      // the user moved the handle
    {
        const QList<int> l = sizes();
        const int all = l.value(0) + l.value(1);
        if (all > 0) m_share = qBound(1, qRound(1000.0 * l.value(0) / all), 999);
        return m_share;
    }

protected:
    void resizeEvent(QResizeEvent *e) override
    {
        QSplitter::resizeEvent(e);
        apply();
    }

private:
    void apply()
    {
        const int all = (orientation() == Qt::Horizontal ? width() : height()) - handleWidth();
        if (count() == 2 && all > 0) setSizes({int(qint64(all) * m_share / 1000), all - int(qint64(all) * m_share / 1000)});
    }
    int m_share = 500;
};

// the ring with the buttons of the tables above it; they are there only when there is more than one
class RingBox : public QWidget {
public:
    RingBox(MapPane *pane, QWidget *parent) : QWidget(parent), m_pane(pane) { pane->setParent(this); }
    QList<PushButton *> buttons;
    void place()
    {
        int x = S(2), h = 0;
        for (PushButton *b : std::as_const(buttons)) {
            const int w = qMax(S(50), buttonNeed(b) + S(8));
            b->setGeometry(x, S(1), w, S(19));
            x += w + S(2);
            h = S(22);
        }
        m_pane->setGeometry(0, h, width(), qMax(0, height() - h));
    }

protected:
    void resizeEvent(QResizeEvent *) override { place(); }

private:
    MapPane *m_pane;
};
}

class BittorrentView : public NetworkView {
    Q_OBJECT
public:
    using NetworkView::NetworkView;

    QList<RowColumn> columns() const override
    {
        RowColumn name = columns::name(170), address = columns::address(160), state = columns::state(190), kind, bits, seen;
        name.title = tr("Name or ID");
        name.text = [](const NetRow &r) { return r.hasServer ? ServerModel::rowName(r) : idText(r.node.extra.value(btmap::kNodeId).toByteArray()); };
        kind.title = QObject::tr("Kind");
        kind.width = 120;
        kind.text = [](const NetRow &r) {
            if (!r.hasServer) return tr("DHT node");
            if (r.server.address.contains(QLatin1String("://"))) return tr("Tracker");
            //: Networks page, BitTorrent: a computer that gives a new DHT node its first addresses
            return r.server.isStatic ? tr("DHT node (added)") : tr("Bootstrap router");
        };
        //: Networks page, a column: how many bits at the start of a node's ID are the same as in our own
        bits.title = tr("Shared bits");
        bits.width = 70;
        bits.right = true;
        bits.text = [](const NetRow &r) { return r.hasNode ? fmt::number(mapdraw::sharedBits(r.node.place)) : QString(); };
        bits.sort = [](const NetRow &r) { return QVariant(r.hasNode ? depthOf(r.node.place) : -1.0); };
        //: Networks page, a column: for how long the map has seen this node ("4 min 12 s")
        seen.title = tr("Seen for");
        seen.width = 80;
        seen.right = true;
        seen.text = [this](const NetRow &r) { return r.hasNode ? seenFor(r.node) : QString(); };
        seen.sort = [this](const NetRow &r) { return QVariant(r.hasNode ? m_map.taken - r.node.since : qint64(-1)); };
        state.text = [](const NetRow &r) {
            //: Networks page, BitTorrent: the state of a node that is in the table of DHT nodes
            return r.hasServer ? ServerModel::serverStatusText(r.server) : tr("In use");
        };
        QList<RowColumn> l{name, address, kind, bits, seen, state};
        for (RowColumn &c : l)
            c.color = [this](const NetRow &r) { return r.hasServer ? QColor() : color(isOld(r.node) ? oldKey() : newKey()); };
        return l;
    }

    QWidget *createPanes(QWidget *parent) override
    {
        auto *across = splitter(Qt::Horizontal, QStringLiteral("btMapAcross"), parent);
        m_ring = new MapCanvas;
        m_ring->setObjectName(QStringLiteral("btMapRing"));
        m_ring->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { drawRing(p, r, hits); });
        addCanvas(m_ring);
        auto *ringPane = new MapPane(tr("DHT nodes by ID (middle = closest to yours)"), m_ring);
        ringPane->setLegend({{oldKey(), tr("seen for 15 min"), mapdraw::Shape::Full},
                             {newKey(), tr("newer"), mapdraw::Shape::Ring},
                             //: legend of a picture: the place of what a search in the network looks for
                             {targetKey(), tr("lookup"), mapdraw::Shape::SquareRing}});
        m_box = new RingBox(ringPane, across);
        m_box->setMinimumSize(SS(120, 60));
        across->addWidget(m_box);

        auto *down = splitter(Qt::Vertical, QStringLiteral("btMapDown"), across);
        auto *top = splitter(Qt::Horizontal, QStringLiteral("btMapTop"), down);
        m_buckets = new MapCanvas;
        m_buckets->setObjectName(QStringLiteral("btMapBuckets"));
        m_buckets->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { drawBuckets(p, r, hits); });
        addCanvas(m_buckets, false);
        auto *bucketPane = new MapPane(tr("DHT nodes per bucket (bits shared)"), m_buckets);
        bucketPane->setLegend({{oldKey(), tr("in use")}, {spareKey(), tr("spare")}});
        top->addWidget(bucketPane);
        m_messages = new MapCanvas;
        m_messages->setObjectName(QStringLiteral("btMapMessages"));
        m_messages->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { drawMessages(p, r, hits); });
        addCanvas(m_messages, false);
        auto *messagePane = new MapPane(tr("DHT messages, last hour"), m_messages);
        const QStringList names{tr("find peers"), tr("find node"), tr("announce"), tr("ping")};
        QList<LegendEntry> legend;
        for (int i = 0; i < names.size(); ++i) legend << LegendEntry{messageKinds().at(i).colorKey, names.at(i)};
        messagePane->setLegend(legend);
        top->addWidget(messagePane);
        down->addWidget(top);

        m_lookups = new MxListView;
        m_lookups->setObjectName(QStringLiteral("btMapLookups"));
        m_model = new LookupModel(this);
        auto *proxy = new QSortFilterProxyModel(this);
        proxy->setSourceModel(m_model);
        proxy->setSortRole(SortRole);
        m_lookups->header()->setSortIndicatorClearable(true);
        m_lookups->header()->setSortIndicator(-1, Qt::AscendingOrder);
        m_lookups->setModel(proxy);
        m_lookups->setDefaultColumnWidths({30, 70, 200, 54, 54, 58, 40});
        m_lookups->setFillColumns({LookupModel::For});
        m_lookups->setStateKey(core()->settings(), QStringLiteral("network_bittorrent_lookups"));
        m_lookupPane = new MapPane(lookupCaption(0, 0), m_lookups);
        down->addWidget(m_lookupPane);
        across->addWidget(down);
        restore(top, 45);        // the four words of the messages' legend need the wider half
        restore(down, 65);
        restore(across, 30);
        return across;
    }

    void showMap(const NetworkMap &map, const MapHistory &history) override
    {
        m_map = map;
        m_history = history;
        m_tables.clear();
        QList<QVariantMap> silent;
        for (const QVariant &v : map.figures.value(btmap::kTables).toList()) {
            const QVariantMap t = v.toMap();
            int nodes = 0;
            for (const QVariant &n : t.value(btmap::kInUse).toList()) nodes += n.toInt();
            (nodes > 0 ? m_tables : silent) << t;
        }
        // an address that no node was ever reached through (a virtual adapter) is not worth a button
        if (m_tables.isEmpty() && !silent.isEmpty()) m_tables << silent.first();
        chooseTable(m_table);
        // the tab put its own sentence there when BitTorrent is switched off
        if (m_tables.isEmpty() && m_ring->message().isEmpty())
            showMessage(ServerModel::networkStateText(core()->network()->status(Net::BitTorrent), true));
        placeButtons();
        refreshAll();
        tab()->list()->viewport()->update();   // "seen for" grows
    }

    void showSelection(const QString &id) override
    {
        for (const MapNode &n : std::as_const(m_map.nodes))   // a node of the other table: that one is shown
            if (n.id == id) {
                pickTable(n.extra.value(btmap::kTable).toString());
                break;
            }
        NetworkView::showSelection(id);
    }

    QString headerWords(const NetworkMap &map) const override
    {
        const int n = map.figures.value(btmap::kStored).toInt();
        //: Networks page, after the state of BitTorrent. The DHT keeps on this computer who has torrents of other people
        return n > 0 ? tr("torrents of others noted here: %1").arg(fmt::number(n)) : QString();
    }

    void extendMenu(QMenu *menu, const QList<NetRow> &rows) override
    {
        QStringList rowIds, ids;
        for (const NetRow &r : rows) {
            if (!r.hasNode) continue;
            rowIds << r.id;
            ids << QString::fromLatin1(r.node.extra.value(btmap::kNodeId).toByteArray().toHex());
        }
        QAction *copy = menu->addAction(tr("Copy ID"), this, [ids] { QGuiApplication::clipboard()->setText(ids.join(QLatin1Char('\n'))); });
        copy->setEnabled(!ids.isEmpty() && !hideAddresses());
        selmenu::targets(copy, rowIds);
    }

private:
    PaneSplitter *splitter(Qt::Orientation o, const QString &name, QWidget *parent)
    {
        auto *s = new PaneSplitter(o, parent);
        s->setObjectName(name);
        s->setChildrenCollapsible(false);
        return s;
    }
    void restore(PaneSplitter *s, int percent)
    {
        const QString key = keys::ui::splitterKey(s->objectName());
        const int saved = core()->settings()->value(key).toByteArray().toInt();       // 0: none
        s->setShare(saved > 0 && saved < 1000 ? saved : percent * 10);
        connect(s, &QSplitter::splitterMoved, this, [this, s, key] { core()->settings()->setValue(key, QByteArray::number(s->takeShare())); });
    }

    bool isOld(const MapNode &n) const { return m_map.taken - n.since >= kOldMs; }
    QString seenFor(const MapNode &n) const { return fmt::etaText(int(qBound(qint64(0), (m_map.taken - n.since) / 1000, qint64(INT_MAX)))); }

    QVariantMap table() const
    {
        for (const QVariantMap &t : m_tables)
            if (t.value(btmap::kKey).toString() == m_table) return t;
        return {};
    }
    // the table named, else the one with the most nodes
    void chooseTable(const QString &key)
    {
        QString best;
        int most = -1;
        for (const QVariantMap &t : std::as_const(m_tables)) {
            const QString k = t.value(btmap::kKey).toString();
            if (k == key) {
                m_table = key;
                return;
            }
            int nodes = 0;
            for (const QVariant &n : t.value(btmap::kInUse).toList()) nodes += n.toInt();
            if (nodes > most) {
                most = nodes;
                best = k;
            }
        }
        m_table = best;
    }
    void pickTable(const QString &key)
    {
        if (key == m_table) return;
        chooseTable(key);
        placeButtons();
        refreshAll();
    }
    void placeButtons()
    {
        const int want = m_tables.size() > 1 ? int(m_tables.size()) : 0;
        while (m_box->buttons.size() > want) delete m_box->buttons.takeLast();
        while (m_box->buttons.size() < want) {
            const int i = int(m_box->buttons.size());
            auto *b = new PushButton(QString(), m_box);
            b->setObjectName(QStringLiteral("btnDhtTable_%1").arg(i));
            b->setCheckable(true);
            connect(b, &QPushButton::clicked, this, [this, i] {
                if (i < m_tables.size()) pickTable(m_tables.at(i).value(btmap::kKey).toString());
                placeButtons();   // the one that is shown stays pressed
            });
            m_box->buttons << b;
            b->show();
        }
        int count[2] = {0, 0}, at[2] = {0, 0};
        for (const QVariantMap &t : std::as_const(m_tables)) ++count[t.value(btmap::kIpv6).toBool()];
        for (int i = 0; i < want; ++i) {
            const QVariantMap &t = m_tables.at(i);
            const bool six = t.value(btmap::kIpv6).toBool();
            QString text = six ? QStringLiteral("IPv6") : QStringLiteral("IPv4");
            ++at[six];
            if (count[six] > 1) text += QStringLiteral(" (%1)").arg(at[six]);
            m_box->buttons.at(i)->setText(text);
            m_box->buttons.at(i)->setToolTip(tr("Show the DHT nodes known through this computer's address %1").arg(shownAddress(t.value(btmap::kKey).toString())));
            m_box->buttons.at(i)->setChecked(t.value(btmap::kKey).toString() == m_table);
        }
        m_box->place();
    }

    QString lookupCaption(int shown, int running) const
    {
        return shown < running ? tr("DHT lookups running now (%1 of %2)").arg(fmt::number(shown), fmt::number(running))
                               : tr("DHT lookups running now (%1)").arg(fmt::number(running));
    }
    // a lookup keeps its number while it runs: the picture and the list name it by it
    void refreshAll()
    {
        const QVariantMap all = m_map.figures.value(btmap::kLookups).toMap();
        QList<LookupRow> rows;
        QSet<int> used;
        QHash<QString, int> numbers;
        m_runs.clear();
        for (const MapRun &r : std::as_const(m_map.runs)) {
            if (all.value(r.id).toMap().value(btmap::kTable).toString() != m_table) continue;
            m_runs << r;
            if (const int n = m_numbers.value(r.id)) {
                numbers.insert(r.id, n);
                used.insert(n);
            }
        }
        for (const MapRun &r : std::as_const(m_runs)) {
            const QVariantMap x = all.value(r.id).toMap();
            if (!numbers.contains(r.id)) {
                int n = 1;
                while (used.contains(n)) ++n;
                used.insert(n);
                numbers.insert(r.id, n);
            }
            rows << LookupRow{r.id, numbers.value(r.id), r.kind, whatFor(r), !r.subject.isEmpty(), x.value(btmap::kWaiting).toInt(), r.answered,
                              x.value(btmap::kTimeouts).toInt(), x.value(btmap::kLeft).toInt()};
        }
        std::sort(rows.begin(), rows.end(), [](const LookupRow &a, const LookupRow &b) { return a.number < b.number; });
        m_numbers = numbers;
        m_model->setRows(rows);
        m_lookupPane->setCaption(lookupCaption(int(rows.size()), table().value(btmap::kRunning).toInt()));
        redraw();
    }
    static QString whatFor(const MapRun &r)
    {
        return !r.subject.isEmpty() ? r.subject : r.kind == btmap::Refresh ? tr("nodes near your ID") : idText(r.target);
    }

    // ---- the panes

    void drawRing(QPainter &p, const QRect &r, QList<MapHit> &hits)
    {
        const QVariantMap t = table();
        const double radius = qMin(r.width(), r.height()) / 2.0 - S(8);
        if (t.isEmpty() || radius < S(16)) return;
        const QPointF mid = QRectF(r).center();
        // the scale grows in steps of eight bits, so the nodes stay where they are while the table grows
        const int rings = qBound(16, (int(t.value(btmap::kInUse).toList().size()) + 7) / 8 * 8, 64);
        // most nodes share few bits: the outer rings get more room
        auto at = [&](double depth) { return radius * (1.0 - 0.94 * std::pow(qBound(0.0, depth / rings, 1.0), 0.65)); };
        auto spot = [&](const QByteArray &place) {
            const double a = mapdraw::angleOf(place, QString(), mapdraw::sharedBits(place) + 1), d = at(depthOf(place));
            return QPointF(mid.x() + d * std::sin(a), mid.y() - d * std::cos(a));
        };
        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(color(keys::colors::ListGrid), uiLine()));
        double last = radius + S(100);
        for (int i = 0; i <= rings; ++i) {
            if (last - at(i) < S(6)) continue;
            last = at(i);
            p.drawEllipse(mid, last, last);
        }
        p.restore();

        mapdraw::Labels labels(&p, r);
        const double size = radius < S(90) ? S(3) : S(4);
        const QRectF own = mapdraw::dot(&p, mid, S(8), color(newKey()));
        labels.block(own);
        for (int pass = 0; pass < 2; ++pass)          // the newer ones on top
            for (const MapNode &n : std::as_const(m_map.nodes)) {
                if (isOld(n) != (pass == 0) || n.extra.value(btmap::kTable).toString() != m_table) continue;
                const QRectF a = mapdraw::dot(&p, spot(n.place), pass == 0 ? size : size + S(1), color(pass == 0 ? oldKey() : newKey()),
                                              pass == 0 ? mapdraw::Shape::Full : mapdraw::Shape::Ring);
                hits << MapHit{n.id, a, nodeTip(n)};
            }
        for (const MapRun &run : std::as_const(m_runs)) {
            const QByteArray place = distance8(run.target, t.value(btmap::kOwnId).toByteArray());
            const QRectF a = mapdraw::dot(&p, spot(place), S(9), color(targetKey()), mapdraw::Shape::SquareRing);
            labels.block(a);
            const int number = m_numbers.value(run.id);
            hits << MapHit{QString(), a, tr("Lookup %1: %2, %3").arg(QString::number(number), LookupModel::kindText(run.kind), whatFor(run))};
        }
        for (int i = 0; i < m_runs.size(); ++i) {     // after all squares are known
            const QRectF a = hits.at(hits.size() - m_runs.size() + i).area;
            labels.put(a, QString::number(m_numbers.value(m_runs.at(i).id)), color(targetKey()));
        }
        //: a picture of a network: the user's own computer in the middle
        labels.put(own, tr("You"), color(keys::colors::GraphText));
        hits << MapHit{QString(), own, tr("You, with the ID %1").arg(idText(t.value(btmap::kOwnId).toByteArray()))};
        if (m_map.nodesLeftOut > 0)
            draw::text(&p, QRect(r.left() + S(4), r.bottom() - S(16), r.width() - S(8), S(14)), Qt::AlignLeft,
                       tr("%1 of %2 shown").arg(fmt::number(m_map.nodes.size()), fmt::number(m_map.nodes.size() + m_map.nodesLeftOut)));
    }
    QString nodeTip(const MapNode &n) const
    {
        return QStringList{tr("Address: %1").arg(shownAddress(n.address)), tr("ID: %1").arg(idText(n.extra.value(btmap::kNodeId).toByteArray())),
                           tr("Bits shared with your ID: %1").arg(fmt::number(mapdraw::sharedBits(n.place))),
                           tr("Seen by this map for: %1").arg(seenFor(n))}.join(QLatin1Char('\n'));
    }

    void drawBuckets(QPainter &p, const QRect &r, QList<MapHit> &hits)
    {
        const QVariantMap t = table();
        const QVariantList use = t.value(btmap::kInUse).toList(), spare = t.value(btmap::kSpare).toList();
        const QFontMetrics fm(p.font());
        const int axis = fm.horizontalAdvance(QStringLiteral("128")) + S(6);
        const QRect plot(r.left() + axis, r.top() + S(3) + fm.height(), r.width() - axis - S(4), r.height() - S(5) - 2 * fm.height());
        if (t.isEmpty() || plot.width() < S(30) || plot.height() < S(14)) return;
        // heights by the square root: 8 places beside 128 can still be read
        auto height = [&](int n) { return int(std::sqrt(qBound(0, n, 128) / 128.0) * plot.height()); };
        const QColor grid = color(keys::colors::ListGrid), text = color(keys::colors::GraphText);
        for (int n : {128, 32, 8}) {
            const int y = plot.bottom() + 1 - height(n);
            p.fillRect(QRect(plot.left(), y, plot.width(), uiLine()), grid);
            p.setPen(text);
            draw::text(&p, QRect(r.left(), y - fm.height() / 2, axis - S(4), fm.height()), Qt::AlignRight, QString::number(n));
        }
        const int count = qMax(8, int(use.size()));
        const double pitch = double(plot.width()) / count;
        const int every = qMax(1, int(std::ceil((fm.horizontalAdvance(QStringLiteral("88")) + S(3)) / pitch)));
        for (int i = 0; i < count; ++i) {
            const int x = plot.left() + int(i * pitch), next = plot.left() + int((i + 1) * pitch);
            const int w = qMax(3 * uiLine(), next - x - qMax(uiLine(), S(2)));
            const int narrow = qMax(uiLine(), w / 4), wide = w - narrow;
            const int inUse = use.value(i).toInt(), extra = spare.value(i).toInt(), room = btmap::bucketRoom(i);
            if (i < use.size()) {
                const QRect place(x, plot.bottom() + 1 - height(room), wide, height(room));
                p.fillRect(place, grid);
                p.fillRect(place.adjusted(uiLine(), uiLine(), -uiLine(), 0), color(keys::colors::GraphBackground));
                p.fillRect(QRect(x, plot.bottom() + 1 - height(inUse), wide, height(inUse)), color(oldKey()));
                p.fillRect(QRect(x + wide, plot.bottom() + 1 - height(extra), narrow, height(extra)), color(spareKey()));
                p.setPen(text);
                // the two-digit ones stand at different heights: they may be a little wider than their bar
                if (fm.horizontalAdvance(QString::number(inUse)) <= pitch + S(2))
                    draw::text(&p, QRect(x - S(4), place.top() - fm.height(), next - x + S(8), fm.height()), Qt::AlignHCenter, QString::number(inUse));
                const QString what = i + 1 < use.size() ? tr("Bits shared with your ID: %1").arg(i) : tr("Bits shared with your ID: %1 or more").arg(i);
                hits << MapHit{QString(), QRectF(x, r.top(), next - x, r.height()),
                               what + QLatin1Char('\n') + tr("%1 of %2 places in use").arg(QString::number(inUse), QString::number(room))
                                   + QLatin1Char('\n') + tr("Spare nodes: %1").arg(extra)};
            }
            if (i % every == 0) {
                p.setPen(text);
                draw::text(&p, QRect(x - S(6), plot.bottom() + S(1), next - x + S(12), fm.height()), Qt::AlignHCenter, QString::number(i));
            }
        }
    }

    void drawMessages(QPainter &p, const QRect &r, QList<MapHit> &hits)
    {
        QList<mapdraw::Series> in, out;
        for (const MessageKind &k : messageKinds()) {
            in << mapdraw::Series{k.in, k.colorKey, 6};
            if (!k.out.isEmpty()) out << mapdraw::Series{k.out, k.colorKey, 6};
        }
        const int line = QFontMetrics(p.font()).height();
        auto half = [&](const QRect &h, const QString &title, const QList<mapdraw::Series> &s, const QString &tip) {
            p.setPen(color(keys::colors::GraphText));
            draw::text(&p, QRect(h.left() + S(4), h.top() + S(1), h.width() - S(8), line), Qt::AlignLeft, title);
            mapdraw::history(&p, h.adjusted(0, line, 0, 0), m_history, s);
            hits << MapHit{QString(), QRectF(h), tip};
        };
        half(QRect(r.left(), r.top(), r.width(), r.height() / 2), tr("received per minute"), in, tr("What other nodes asked this computer"));
        half(QRect(r.left(), r.top() + r.height() / 2, r.width(), r.height() - r.height() / 2), tr("sent per minute"), out,
             tr("What this computer asked other nodes. It asks for nodes with \"find peers\" messages too"));
    }

    NetworkMap m_map;
    MapHistory m_history;
    QList<QVariantMap> m_tables;       // that have nodes
    QString m_table;                   // btmap::kKey of the one that is shown
    QList<MapRun> m_runs;              // of that table
    QHash<QString, int> m_numbers;     // MapRun::id -> its number
    MapCanvas *m_ring = nullptr, *m_buckets = nullptr, *m_messages = nullptr;
    RingBox *m_box = nullptr;
    MapPane *m_lookupPane = nullptr;
    MxListView *m_lookups = nullptr;
    LookupModel *m_model = nullptr;
};

NetworkView *createBittorrentView(NetworkTab *tab)
{
    return new BittorrentView(tab);
}

} // namespace mx::ui

#include "view_bittorrent.moc"

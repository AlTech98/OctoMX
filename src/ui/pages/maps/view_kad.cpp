// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Kad" of the Networks page (docs/designs/network-maps/kad.md): the routing table with one column per
// zone, the lookups of this node, and the path of one of them. The list of the tab has the contacts.
#include "ui/pages/maps/network_view.h"

#include <QtCore/QAbstractTableModel>
#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtCore/QtEndian>
#include <QtGui/QAction>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainter>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QMenu>

#include <algorithm>
#include <cmath>

#include "mx/maps/kad_map.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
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
namespace km = mx::kadmap;
using mapdraw::Shape;

struct Look {                                  // how a state is drawn
    QLatin1StringView colorKey;
    Shape shape;
};

Look contactLook(int state)
{
    switch (state) {
    case km::Over2Hours: return {keys::colors::Available, Shape::Square};
    case km::Over1Hour: return {keys::colors::TransferComplete, Shape::Square};
    case km::Under1Hour: return {keys::colors::TransferConnecting, Shape::Square};
    case km::NoAnswer: return {keys::colors::TransferError, Shape::Ring};
    default: return {keys::colors::InactiveText, Shape::SquareRing};
    }
}

QString contactWord(int state)
{
    switch (state) {
    //: Networks page, Kad, a contact of the routing table: how long it is known and answers
    case km::Over2Hours: return QObject::tr("over 2 hours");
    case km::Over1Hour: return QObject::tr("over 1 hour");
    case km::Under1Hour: return QObject::tr("under 1 hour");
    //: Networks page, Kad: a contact others named; it was not asked yet whether it is there
    case km::NotChecked: return QObject::tr("not checked");
    default: return QObject::tr("no answer");
    }
}

Look stepLook(int state)
{
    switch (state) {
    case km::GaveResults: return {keys::colors::GraphPackets, Shape::Square};
    case km::Answered: return {keys::colors::Available, Shape::Full};
    case km::Asked: return {keys::colors::TransferConnecting, Shape::Ring};
    case km::Silent: return {keys::colors::TransferError, Shape::SquareRing};
    default: return {keys::colors::InactiveText, Shape::Ring};
    }
}

bool publishes(int kind) { return kind == km::PublishFile || kind == km::PublishWord; }
bool looksAround(int kind) { return kind == km::LookAround || kind == km::LookAroundSelf || kind == km::FirewallTest; }

QString kindWord(int kind)
{
    switch (kind) {
    case km::Search: return QObject::tr("Search");
    case km::FindSources:
    case km::FindSource: return QObject::tr("Find sources");
    case km::PublishFile: return QObject::tr("Publish file");
    case km::PublishWord: return QObject::tr("Publish word");
    case km::FindBuddy: return QObject::tr("Find buddy");
    case km::FirewallTest: return QObject::tr("Firewall test");
    //: Networks page, Kad: a lookup that only finds new contacts
    default: return QObject::tr("Look around");
    }
}

QString subjectOf(const MapRun &r)
{
    if (r.kind == km::LookAroundSelf) return QObject::tr("your own ID");
    if (r.kind == km::LookAround) return QObject::tr("a random ID");
    return r.subject;
}

quint32 firstBits(const QByteArray &place) { return place.size() < 4 ? 0 : qFromBigEndian<quint32>(place.constData()); }

// the bits shared with the target, with the part between two of them: nodes at the same bit do not hide each other
double heightOf(const QByteArray &place)
{
    if (place.size() < 8) return 0;
    const quint64 v = qFromBigEndian<quint64>(place.constData());
    return v ? 64.0 - std::log2(double(v)) : 64.0;
}

QString clock(qint64 ms) { return QLocale::system().toString(QDateTime::fromMSecsSinceEpoch(ms).time(), QLocale::ShortFormat); }
QString sharedText(const QByteArray &place, bool own)
{
    const int n = mapdraw::sharedBits(place);
    return own ? QObject::tr("%n bit(s) shared with your ID", nullptr, n) : QObject::tr("%n bit(s) shared with the target", nullptr, n);
}
QString versionText(const QVariantMap &extra)
{
    const int v = extra.value(km::kVersion).toInt();
    return v > 0 ? QStringLiteral("v%1").arg(v) : QString();
}

QString contactTip(const MapNode &n)
{
    QStringList l;
    l << QStringLiteral("%1, Kad %2").arg(shownAddress(n.address), versionText(n.extra));
    l << QObject::tr("ID %1").arg(shownAddress(n.extra.value(km::kId).toString().left(8).toUpper())) + QStringLiteral(", ") + sharedText(n.place, true);
    l << (n.state <= km::Under1Hour ? QObject::tr("Known and answering for %1").arg(contactWord(n.state))
          : n.state == km::NotChecked ? QObject::tr("Not checked yet whether it is there") : QObject::tr("Asked whether it is there, no answer yet"));
    if (n.heard > 0) l << QObject::tr("Last answer: %1").arg(fmt::dateTime(QDateTime::fromMSecsSinceEpoch(n.heard)));
    if (!n.extra.value(km::kVerified).toBool()) l << QObject::tr("Its address is not proven, so lookups do not start with it");
    return l.join(QLatin1Char('\n'));
}

// ------------------------------------------------------------------------------------------ the lookups
class RunModel : public QAbstractTableModel {
public:
    enum Column { Kind, For, Asked, Answers, Results, State, Columns };
    using QAbstractTableModel::QAbstractTableModel;

    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : int(m_runs.size()); }
    int columnCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : Columns; }

    // the newest first, before and after: a row stays the same one while its lookup is there
    void setRuns(const QList<MapRun> &runs)
    {
        for (int i = int(m_runs.size()) - 1; i >= 0; --i) {
            if (std::any_of(runs.begin(), runs.end(), [&](const MapRun &r) { return r.id == m_runs.at(i).id; })) continue;
            beginRemoveRows({}, i, i);
            m_runs.removeAt(i);
            endRemoveRows();
        }
        for (int i = 0; i < runs.size(); ++i) {
            if (i >= m_runs.size() || m_runs.at(i).id != runs.at(i).id) {
                beginInsertRows({}, i, i);
                m_runs.insert(i, runs.at(i));
                endInsertRows();
            } else if (!(m_runs.at(i) == runs.at(i))) {
                m_runs[i] = runs.at(i);
                emit dataChanged(index(i, 0), index(i, Columns - 1));
            }
        }
    }
    QString idAt(const QModelIndex &i) const { return i.isValid() ? m_runs.value(i.row()).id : QString(); }

    QVariant data(const QModelIndex &i, int role) const override
    {
        if (!i.isValid() || i.row() >= m_runs.size()) return {};
        const MapRun &r = m_runs.at(i.row());
        switch (role) {
        case Qt::DisplayRole:
            switch (i.column()) {
            case Kind: return kindWord(r.kind);
            case For: return subjectOf(r);
            case Asked: return fmt::number(r.asked);
            case Answers: return fmt::number(r.answered);
            case Results: return r.results < 0 ? QString() : fmt::number(r.results);
            //: Networks page, Kad: the state of a lookup
            default: return r.ended ? QObject::tr("ended") : QObject::tr("running");
            }
        case Qt::ForegroundRole: return color(r.ended ? keys::colors::ListText : keys::colors::Available);
        case Qt::TextAlignmentRole: return int((i.column() >= Asked && i.column() <= Results ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
        case IdRole: return r.id;
        default: return {};
        }
    }
    QVariant headerData(int section, Qt::Orientation o, int role) const override
    {
        if (o != Qt::Horizontal) return {};
        if (role == Qt::TextAlignmentRole) return int((section >= Asked && section <= Results ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
        if (role != Qt::DisplayRole) return {};
        switch (section) {
        case Kind: return QObject::tr("Kind");
        //: Networks page, Kad, a column: what a lookup looks for (a word, a file)
        case For: return QObject::tr("For");
        //: Networks page, Kad, a column: how many nodes a lookup asked
        case Asked: return QObject::tr("Asked");
        //: Networks page, Kad, a column: how many nodes answered a lookup
        case Answers: return QObject::tr("Answers");
        case Results: return QObject::tr("Results");
        case State: return QObject::tr("State");
        default: return {};
        }
    }

private:
    static QColor color(QLatin1StringView key) { return mx::ui::color(key); }
    QList<MapRun> m_runs;
};

// ------------------------------------------------------------------------------------------ the view
class KadView : public NetworkView {
public:
    using NetworkView::NetworkView;

    QList<RowColumn> columns() const override;
    QWidget *createPanes(QWidget *parent) override;
    void showMap(const NetworkMap &map, const MapHistory &) override;
    QString headerWords(const NetworkMap &map) const override;
    void extendMenu(QMenu *menu, const QList<NetRow> &rows) override;

private:
    const MapRun *shownRun() const;
    void showRun();
    void placePanes();
    void paintTable(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void paintPath(QPainter &p, const QRect &r, QList<MapHit> &hits) const;

    NetworkMap m_map;
    QList<km::Zone> m_zones;                   // the closest first
    QList<QList<int>> m_inZone;                // per zone: indexes in m_map.nodes
    MapCanvas *m_table = nullptr, *m_path = nullptr;
    MapPane *m_tablePane = nullptr, *m_runsPane = nullptr, *m_pathPane = nullptr;
    MxListView *m_runs = nullptr;
    RunModel *m_runModel = nullptr;
    QSplitter *m_across = nullptr, *m_left = nullptr;
    bool m_placed = false;                     // the splitters have their sizes
    QString m_chosen;                          // the lookup the user clicked; empty: the newest one that says most
    QString m_message;                         // of the frame ("Kad is switched off.")

protected:
    void showMessage(const QString &text) override
    {
        m_message = text;
        NetworkView::showMessage(text);
    }
};

QList<RowColumn> KadView::columns() const
{
    QList<RowColumn> l;
    const auto plain = [](const NetRow &r) { return r.hasNode ? color(keys::colors::ListText) : QColor(); };
    const auto column = [&](const QString &title, int width, std::function<QString(const NetRow &)> text) -> RowColumn & {
        RowColumn c;
        c.title = title;
        c.width = width;
        c.text = std::move(text);
        c.color = plain;
        l << c;
        return l.last();
    };
    column(QObject::tr("ID"), 90, [](const NetRow &r) {
        if (r.hasNode) return shownAddress(r.node.extra.value(km::kId).toString().left(8).toUpper());
        return r.server.isStatic ? QString() : shownAddress(ServerModel::rowName(r));
    });
    column(QObject::tr("Kind"), 100, [](const NetRow &r) {
        //: Networks page, Kad: the kind of a row, a node of the routing table
        return r.hasServer && r.server.isStatic ? coreText(QStringLiteral("Bootstrap node")) : r.hasNode ? QObject::tr("Contact") : QString();
    });
    RowColumn &bits = column(QObject::tr("Bits"), 44, [](const NetRow &r) { return r.hasNode ? fmt::number(mapdraw::sharedBits(r.node.place)) : QString(); });
    bits.right = true;
    bits.sort = [](const NetRow &r) { return r.hasNode ? heightOf(r.node.place) : -1.0; };
    column(QObject::tr("Address"), 150, &ServerModel::rowAddress);
    column(QObject::tr("Version"), 56, [](const NetRow &r) { return r.hasNode ? versionText(r.node.extra) : QString(); });
    RowColumn &known = column(QObject::tr("Known for"), 110, [](const NetRow &r) {
        return r.hasNode ? contactWord(r.node.state) : ServerModel::serverStatusText(r.server);
    });
    known.sort = [](const NetRow &r) { return r.hasNode ? r.node.state : int(km::ContactStates); };
    known.color = [](const NetRow &r) { return r.hasNode ? color(contactLook(r.node.state).colorKey) : QColor(); };
    const auto time = [](qint64 MapNode::*at) {
        return [at](const NetRow &r) { return r.hasNode && r.node.*at > 0 ? fmt::dateTime(QDateTime::fromMSecsSinceEpoch(r.node.*at)) : QString(); };
    };
    const auto timeSort = [](qint64 MapNode::*at) { return [at](const NetRow &r) { return r.hasNode ? r.node.*at : qint64(0); }; };
    //: Networks page, Kad, a column: when a contact came into the routing table
    column(QObject::tr("Since"), 120, time(&MapNode::since)).sort = timeSort(&MapNode::since);
    RowColumn &heard = column(QObject::tr("Last answer"), 130, time(&MapNode::heard));
    heard.sort = timeSort(&MapNode::heard);
    heard.fill = true;
    return l;
}

QWidget *KadView::createPanes(QWidget *parent)
{
    auto *across = new ProportionalSplitter(Qt::Horizontal, parent);
    across->setObjectName(QStringLiteral("kadPanes"));
    auto *left = new ProportionalSplitter(Qt::Vertical, across);
    left->setObjectName(QStringLiteral("kadPanesLeft"));

    m_table = new MapCanvas;
    m_table->setObjectName(QStringLiteral("kadTable"));
    m_table->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { paintTable(p, r, hits); });
    m_tablePane = new MapPane(QString(), m_table, left);
    const auto entry = [](const Look &k, const QString &text) { return LegendEntry{QString(k.colorKey), text, k.shape}; };
    m_tablePane->setLegend({entry(contactLook(km::Over2Hours), QObject::tr("> 2 h")), entry(contactLook(km::Over1Hour), QObject::tr("> 1 h")),
                            entry(contactLook(km::Under1Hour), QObject::tr("< 1 h")), entry(contactLook(km::NotChecked), contactWord(km::NotChecked)),
                            entry(contactLook(km::NoAnswer), contactWord(km::NoAnswer))});

    m_runs = new MxListView;
    m_runs->setObjectName(QStringLiteral("kadLookups"));
    m_runs->setSortingEnabled(false);
    m_runs->setSelectionMode(QAbstractItemView::SingleSelection);
    m_runModel = new RunModel(this);
    m_runs->setModel(m_runModel);
    m_runs->setDefaultColumnWidths({84, 116, 44, 58, 50, 50});
    m_runs->setFillColumns({RunModel::For});
    m_runs->setStateKey(core()->settings(), QStringLiteral("kadLookups"));
    m_runsPane = new MapPane(QString(), m_runs, left);
    connect(m_runs->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        const QModelIndexList l = m_runs->selectedSourceRows();
        m_chosen = l.isEmpty() ? QString() : m_runModel->idAt(l.first());
        showRun();
    });

    m_path = new MapCanvas;
    m_path->setObjectName(QStringLiteral("kadPath"));
    m_path->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &hits) { paintPath(p, r, hits); });
    m_pathPane = new MapPane(QString(), m_path, across);

    addCanvas(m_table);
    addCanvas(m_path);
    m_across = across;
    m_left = left;
    for (ProportionalSplitter *s : {across, left}) {
        const QString key = keys::ui::splitterKey(s->objectName());
        connect(s, &QSplitter::splitterMoved, this, [this, s, key] { core()->settings()->setValue(key, s->saveState()); });
    }
    showMap({}, {});
    return across;
}

// sizes set before the panes are on the screen are lost in the first small ones they pass through
void KadView::placePanes()
{
    if (m_placed || !m_across->isVisible()) return;
    m_placed = true;
    m_across->setSizes({S(500), S(520)});
    m_left->setSizes({S(170), S(112)});
    for (QSplitter *s : {m_across, m_left}) {
        const QByteArray kept = core()->settings()->value(keys::ui::splitterKey(s->objectName())).toByteArray();
        if (!kept.isEmpty()) s->restoreState(kept);
    }
}

void KadView::showMap(const NetworkMap &map, const MapHistory &)
{
    placePanes();
    m_map = map;
    m_zones = km::zonesFromVariant(map.figures.value(km::kZones));
    m_inZone = QList<QList<int>>(m_zones.size());
    for (int i = 0; i < map.nodes.size() && !m_zones.isEmpty(); ++i) {
        // the zones cover every distance: the last one that does not begin behind the contact has it
        const quint32 at = firstBits(map.nodes.at(i).place);
        const auto next = std::upper_bound(m_zones.cbegin(), m_zones.cend(), at, [](quint32 v, const km::Zone &z) { return v < z.prefix; });
        m_inZone[qMax<qsizetype>(0, next - m_zones.cbegin() - 1)] << i;
    }
    for (QList<int> &l : m_inZone)
        std::stable_sort(l.begin(), l.end(), [&](int a, int b) { return map.nodes.at(a).state < map.nodes.at(b).state; });
    m_tablePane->setCaption(QObject::tr("Routing table: %n zone(s), one column each", nullptr, int(m_zones.size())));
    m_runsPane->setCaption(QObject::tr("Lookups of this computer (%1 running)").arg(fmt::number(map.figures.value(km::kLookups).toInt())));
    m_runModel->setRuns(map.runs);
    m_table->refresh();
    showRun();
}

// what the user clicked, else the newest search with a path, else the newest lookup with one
const MapRun *KadView::shownRun() const
{
    const MapRun *best = nullptr;
    for (const MapRun &r : m_map.runs) {
        if (r.id == m_chosen) return &r;
        if (r.steps.isEmpty()) continue;
        if (!best || (best->kind != km::Search && r.kind == km::Search)) best = &r;
    }
    return best;
}

void KadView::showRun()
{
    const MapRun *r = shownRun();
    const QString what = !r ? QString() : r->kind == km::Search ? QStringLiteral("\"%1\"").arg(subjectOf(*r)) : subjectOf(*r);
    m_pathPane->setCaption(!r ? QObject::tr("The path of a lookup")
                           //: Networks page, Kad, over a picture. %1: the kind ("Search"); %2: what it looks for
                           : what.isEmpty() ? QObject::tr("%1: bits shared with the target, over time").arg(kindWord(r->kind))
                                            : QObject::tr("%1 %2: bits shared with the target, over time").arg(kindWord(r->kind), what));
    const auto entry = [](int state, const QString &text) { return LegendEntry{QString(stepLook(state).colorKey), text, stepLook(state).shape}; };
    QList<LegendEntry> legend{entry(km::Answered, QObject::tr("answered"))};
    if (!r || !looksAround(r->kind))
        //: Networks page, Kad, the legend of a lookup: nodes that gave results / that stored our entry
        legend << entry(km::GaveResults, r && publishes(r->kind) ? QObject::tr("stored it") : r && r->kind == km::FindBuddy ? QObject::tr("made an offer") : QObject::tr("gave results"));
    legend << entry(km::Asked, QObject::tr("waiting")) << entry(km::Silent, QObject::tr("no answer"))
           //: Networks page, Kad, the legend of a lookup: a node another one named, which was not asked
           << entry(km::HeardOf, QObject::tr("only named"));
    m_pathPane->setLegend(legend);
    if (m_message.isEmpty())
        m_path->setMessage(!r ? QObject::tr("Search for something: the map shows who answers.")
                           : r->steps.isEmpty() ? QObject::tr("The path of this lookup was not recorded: it began before this page was opened.") : QString());
    m_path->refresh();
}

QString KadView::headerWords(const NetworkMap &map) const
{
    QStringList l;
    const qint64 users = map.figures.value(km::kUsers).toLongLong(), stored = map.figures.value(km::kStored).toLongLong();
    //: Networks page, Kad: an estimate. %1: a number
    if (users > 0) l << QObject::tr("about %1 users").arg(fmt::number(users));
    //: Networks page, Kad: what this computer keeps for the others of the network. %1: a number
    if (stored > 0) l << QObject::tr("stores %1 entries").arg(fmt::number(stored));
    if (map.nodesLeftOut > 0)
        l << QObject::tr("%1 of %2 contacts listed").arg(fmt::number(map.nodes.size()), fmt::number(map.nodes.size() + map.nodesLeftOut));
    return l.join(QStringLiteral(", "));
}

void KadView::extendMenu(QMenu *menu, const QList<NetRow> &rows)
{
    QStringList ids, texts;
    for (const NetRow &r : rows) {
        const QString id = r.hasNode ? r.node.extra.value(km::kId).toString().toUpper() : QString();
        if (id.isEmpty()) continue;
        ids << r.id;
        texts << id;
    }
    QAction *copy = menu->addAction(QObject::tr("Copy ID"), this, [texts] { QGuiApplication::clipboard()->setText(texts.join(QLatin1Char('\n'))); });
    copy->setEnabled(!ids.isEmpty() && !hideAddresses());
    selmenu::targets(copy, ids);
}

// ---------------------------------------------------------------------------------- the routing table
// Above, the tree: each line down is one more bit shared with our ID, the way to our own zone is marked. Below, the
// contacts of each zone, one on the other, the longest known at the bottom.
void KadView::paintTable(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    if (m_zones.isEmpty()) {
        p.drawText(r.adjusted(S(8), S(4), -S(8), -S(4)), Qt::AlignCenter | Qt::TextWordWrap, QObject::tr("No contacts yet."));
        return;
    }
    const QFontMetrics fm(p.font());
    const QColor text = color(keys::colors::GraphText), grid = color(keys::colors::ListGrid);
    constexpr int kRoom = 10;                  // contacts a zone can have
    const int n = int(m_zones.size()), line = uiLine();
    const int left = r.left() + S(6) + fm.horizontalAdvance(QStringLiteral("00")) + S(4);
    const double wide = double(r.right() - S(4) - left) / n;
    const int foot = fm.height() + S(2);
    const int pitch = qMax(2 * line, qMin(qMin(int(wide), S(11)), (r.height() - foot - S(6)) * 3 / 5 / kRoom));
    const int cell = qMax(line, qMin(int(wide), S(11)) - line), tall = pitch - line;
    const int bottom = r.bottom() - foot, top = bottom - kRoom * pitch;
    const auto columnX = [&](int i) { return left + int(i * wide) + (int(wide) - cell) / 2; };

    p.setPen(text);
    draw::text(&p, QRect(r.left(), top - fm.height() / 2 + S(2), left - S(4) - r.left(), fm.height()), Qt::AlignRight, QString::number(kRoom));
    draw::text(&p, QRect(r.left(), bottom - fm.height() + S(2), left - S(4) - r.left(), fm.height()), Qt::AlignRight, QStringLiteral("0"));
    //: Networks page, Kad, under the routing table: its left end
    const QString nearEnd = QStringLiteral("< ") + QObject::tr("nearest to your ID");
    //: Networks page, Kad, under the routing table: its right end
    const QString farEnd = QObject::tr("the far half of the network") + QStringLiteral(" >");
    const QRect under(left, bottom + S(1), r.right() - S(4) - left, fm.height());
    p.setPen(color(keys::colors::TransferConnecting));
    draw::text(&p, under, Qt::AlignLeft, fmt::elide(nearEnd, fm, under.width()));
    p.setPen(text);
    if (fm.horizontalAdvance(nearEnd) + S(20) + fm.horizontalAdvance(farEnd) <= under.width()) draw::text(&p, under, Qt::AlignRight, farEnd);

    p.setPen(QPen(grid, line));                // a full zone reaches the upper line
    for (const int have : {0, kRoom / 2, kRoom}) p.drawLine(left, bottom - have * pitch, r.right() - S(4), bottom - have * pitch);
    for (int i = 0; i < n; ++i) {
        const km::Zone &z = m_zones.at(i);
        const int x = columnX(i), have = z.count();
        QStringList tip{QObject::tr("Zone at bit %1: %2 of %3 contacts").arg(z.level).arg(have).arg(kRoom)};
        if (z.contacts[km::Over2Hours]) tip << QObject::tr("%n of them known for over 2 hours", nullptr, z.contacts[km::Over2Hours]);
        if (z.nextLookup) tip << QObject::tr("Next lookup of a random ID in it: not before %1").arg(clock(z.nextLookup));
        hits << MapHit{QString(), QRectF(left + i * wide, top, wide, bottom - top), tip.join(QLatin1Char('\n'))};
        int k = 0;
        const auto put = [&](const Look &look, const MapNode *node) {
            const QRect a(x, bottom - (k + 1) * pitch, cell, tall);
            if (look.shape == Shape::Square || qMin(cell, tall) < S(5)) p.fillRect(a, color(look.colorKey));
            else mapdraw::dot(&p, QRectF(a).center(), qMin(cell, tall), color(look.colorKey), look.shape);
            if (node) hits << MapHit{node->id, QRectF(a), contactTip(*node)};
            ++k;
        };
        // the zone's own numbers are complete; contacts beyond the limit of the map have a dot and no row
        const QList<int> &in = m_inZone.at(i);
        if (in.size() == have)
            for (const int at : in) put(contactLook(m_map.nodes.at(at).state), &m_map.nodes.at(at));
        else
            for (int state = 0; state < km::ContactStates; ++state)
                for (int c = 0; c < z.contacts[state]; ++c) put(contactLook(state), nullptr);
    }

    // the tree, when there is room for it
    const int treeTop = r.top() + S(6), treeBottom = top - S(5);
    if (treeBottom - treeTop < S(24)) return;
    int deepest = 1;
    for (const km::Zone &z : m_zones) deepest = qMax(deepest, z.level);
    const auto levelY = [&](int level) { return treeTop + (treeBottom - treeTop) * level / deepest; };
    int step = 1;
    while ((treeBottom - treeTop) * step / deepest < fm.height()) step *= 2;
    p.setPen(text);
    for (int l = 0; l <= deepest; l += step)
        draw::text(&p, QRect(r.left(), levelY(l) - fm.height() / 2, left - S(4) - r.left(), fm.height()), Qt::AlignRight, QString::number(l));
    // the middle of the zones [from, to), which share `level` bits; the branch that has our own ID is drawn last
    const std::function<int(int, int, int)> branch = [&](int from, int to, int level) -> int {
        if (to - from == 1 && m_zones.at(from).level <= level) return columnX(from) + cell / 2;
        if (level >= 32) return columnX(from) + cell / 2;
        int mid = from;
        while (mid < to && !(m_zones.at(mid).prefix >> (31 - level) & 1)) ++mid;
        const bool own = from == 0;
        if (mid == from || mid == to) return branch(from, to, level + 1);   // never in a real table
        const int right = branch(mid, to, level + 1), leftX = branch(from, mid, level + 1), x = (leftX + right) / 2;
        const int y = levelY(level), y1 = levelY(level + 1);
        p.setPen(QPen(color(keys::colors::InactiveText), line));
        p.drawLine(x, y, right, y);
        p.drawLine(right, y, right, y1);
        p.setPen(QPen(color(own ? keys::colors::TransferConnecting : keys::colors::InactiveText), line));
        p.drawLine(leftX, y, x, y);
        p.drawLine(leftX, y, leftX, y1);
        return x;
    };
    branch(0, n, 0);
}

// ------------------------------------------------------------------------------- the path of a lookup
// Across: time; up: bits shared with the target. A node stands where it answered (else where it was asked, else where it
// was named), with a line from the node that named it.
void KadView::paintPath(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const MapRun *run = shownRun();
    if (!run) return;
    const QFontMetrics fm(p.font());
    const QColor text = color(keys::colors::GraphText), grid = color(keys::colors::ListGrid);
    const auto when = [&](const MapStep &s) { return qMax<qint64>(0, (s.answered ? s.answered : s.asked ? s.asked : s.heardOf) - run->started); };
    qint64 last = 1000;
    double most = 8;
    const int reach = m_map.figures.value(km::kReachBits).toInt();
    if (!looksAround(run->kind)) most = qMax<double>(most, reach + 2);
    for (const MapStep &s : run->steps) {
        last = qMax(last, when(s));
        most = qMax(most, std::ceil(heightOf(s.place)) + 1);
    }
    const int left = r.left() + S(6) + fm.horizontalAdvance(QStringLiteral("00")) + S(6);
    const QRect plot(left, r.top() + S(8), r.right() - S(12) - left, r.height() - S(8) - fm.height() - S(6));
    if (plot.width() < S(20) || plot.height() < S(16)) return;
    const auto xOf = [&](qint64 ms) { return plot.left() + double(ms) / last * (plot.width() - 1); };
    const auto yOf = [&](double bits) { return plot.bottom() - bits / most * (plot.height() - 1); };

    // the axes
    int step = 1;
    while (plot.height() * step / most < fm.height() + S(4)) step *= 2;
    for (int b = 0; b <= most; b += step) {
        const int y = int(yOf(b));
        p.setPen(QPen(grid, uiLine()));
        p.drawLine(plot.left(), y, plot.right(), y);
        p.setPen(text);
        draw::text(&p, QRect(r.left(), y - fm.height() / 2, left - S(6) - r.left(), fm.height()), Qt::AlignRight, QString::number(b));
    }
    const qint64 every = qMax<qint64>(200, mapdraw::niceMax(last * S(50) / plot.width()));
    p.setPen(text);
    for (qint64 t = 0; t <= last; t += every) {
        const QString label = (every % 1000 ? QString::number(t / 1000.0, 'f', 1).replace(QLatin1Char('.'), fmt::decimalPoint()) : fmt::number(t / 1000)) + QStringLiteral(" s");
        const int w = fm.horizontalAdvance(label) + S(2);
        draw::text(&p, QRect(qBound(r.left(), int(xOf(t)) - w / 2, r.right() - w), plot.bottom() + S(4), w, fm.height()), Qt::AlignHCenter, label);
    }
    if (!looksAround(run->kind) && reach > 0) {
        const int y = int(yOf(reach));
        p.setPen(QPen(text, uiLine(), Qt::DashLine));
        p.drawLine(plot.left(), y, plot.right(), y);
        const QString words = publishes(run->kind) ? QObject::tr("above: close enough to store it")
                            : run->kind == km::FindBuddy ? QObject::tr("above: close enough to be asked") : QObject::tr("above: close enough to be asked for results");
        // under the line, at the place with the fewest dots
        const QString shown = fmt::elide(words, fm, plot.width());
        const int w = qMin(plot.width(), fm.horizontalAdvance(shown) + S(2));
        QRect best;
        int fewest = -1;
        for (int k = 4; k >= 0; --k) {
            const QRect a(plot.left() + (plot.width() - w) * k / 4, y + S(1), w, fm.height());
            const QRectF around = QRectF(a).adjusted(-S(4), -S(4), S(4), S(4));
            const int dots = int(std::count_if(run->steps.cbegin(), run->steps.cend(),
                                               [&](const MapStep &s) { return around.contains(QPointF(xOf(when(s)), yOf(heightOf(s.place)))); }));
            if (fewest < 0 || dots < fewest) {
                fewest = dots;
                best = a;
            }
        }
        p.setPen(text);
        draw::text(&p, best, Qt::AlignRight, shown);
    }

    // the lines, then the dots: what says most on top
    QHash<QString, int> at;
    for (int i = 0; i < run->steps.size(); ++i)
        if (!at.contains(run->steps.at(i).node)) at.insert(run->steps.at(i).node, i);
    const auto pointOf = [&](const MapStep &s) { return QPointF(xOf(when(s)), yOf(heightOf(s.place))); };
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    for (const MapStep &s : run->steps) {
        const int by = s.from.isEmpty() ? -1 : at.value(s.from, -1);
        if (by < 0) continue;
        QColor c = color(stepLook(s.state).colorKey);
        c.setAlphaF(0.55f);
        p.setPen(QPen(c, uiLine()));
        p.drawLine(pointOf(run->steps.at(by)), pointOf(s));
    }
    p.restore();
    for (const int state : {km::HeardOf, km::Silent, km::Asked, km::Answered, km::GaveResults}) {
        const Look look = stepLook(state);
        for (const MapStep &s : run->steps) {
            if (s.state != state) continue;
            QStringList tip{QStringLiteral("%1, Kad %2").arg(shownAddress(s.node), versionText(s.extra)), sharedText(s.place, false)};
            tip << (s.from.isEmpty() ? QObject::tr("From your own routing table") : QObject::tr("Named by %1").arg(shownAddress(s.from)));
            tip << (s.answered ? QObject::tr("Answered in %1 ms").arg(fmt::number(s.answered - s.asked))
                    : s.state == km::Silent ? QObject::tr("Asked, no answer") : s.asked ? QObject::tr("Asked, no answer yet") : QObject::tr("Not asked"));
            const bool gave = s.results > 0, reached = s.extra.contains(km::kReached);
            if (publishes(run->kind)) {
                if (gave) tip << QObject::tr("Stored it");
                else if (reached) tip << QObject::tr("Got it to store, did not confirm");
            } else if (run->kind == km::FindBuddy) {
                if (gave) tip << QObject::tr("Offered itself as a buddy");
                else if (reached) tip << QObject::tr("Asked to be a buddy, no offer");
            } else if (gave) {
                tip << QObject::tr("%n result(s)", nullptr, s.results);
            } else if (reached) {
                tip << QObject::tr("Asked for results, gave none");
            }
            hits << MapHit{s.node, mapdraw::dot(&p, pointOf(s), S(state == km::HeardOf ? 5 : 7), color(look.colorKey), look.shape), tip.join(QLatin1Char('\n'))};
        }
    }
    if (run->stepsLeftOut > 0) {
        p.setPen(text);
        draw::text(&p, QRect(plot.left(), plot.top(), plot.width(), fm.height()), Qt::AlignLeft, QObject::tr("%n more node(s) not shown", nullptr, run->stepsLeftOut));
    }
}
} // namespace

NetworkView *createKadView(NetworkTab *tab)
{
    return new KadView(tab);
}

} // namespace mx::ui

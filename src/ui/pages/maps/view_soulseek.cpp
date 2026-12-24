// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Soulseek" of the Networks page (docs/designs/network-maps/soulseek.md): who answered the last search,
// our place in the search tree, the searches of others, and the list of the connections to users.
// On Soulseek a user's name is the ID others reach him by: "Hide Addresses" hides the names, too.
#include "ui/pages/maps/network_view.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtGui/QPainter>

#include <algorithm>
#include <cmath>

#include "mx/maps/soulseek_map.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"
#include "ui/pages/maps/map_draw.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/networks/network_tab.h"

namespace mx::ui {

namespace sm = mx::slskmap;
using mapdraw::Shape;

class SoulseekView : public NetworkView {
    Q_OBJECT
public:
    explicit SoulseekView(NetworkTab *tab) : NetworkView(tab)
    {
        m_since.start();
        // "Open for" goes on although nothing in the map changes
        auto *t = new QTimer(this);
        t->setInterval(10000);
        connect(t, &QTimer::timeout, this, [this] {
            if (m_answers && m_answers->isVisible() && !this->tab()->isPaused()) this->tab()->list()->viewport()->update();
        });
        t->start();
    }

    QList<RowColumn> columns() const override;
    QWidget *createPanes(QWidget *parent) override;
    void showMap(const NetworkMap &map, const MapHistory &history) override;
    QString headerWords(const NetworkMap &map) const override;

private:
    qint64 now() const { return m_map.taken + m_since.elapsed(); }
    int source() const { return m_map.figures.value(sm::figure::SearchSource).toInt(); }
    static QString shownUser(const QString &name) { return name.isEmpty() ? tr("not known yet") : shownAddress(name); }
    static QString userOf(const NetRow &r) { return r.hasServer ? ServerModel::rowName(r) : shownUser(r.node.name); }
    static QString kindText(const NetRow &r);
    static QString openedText(const NetRow &r);
    static QString purposeText(const NetRow &r);
    static QColor rowColor(const NetRow &r);
    QString openFor(const NetRow &r) const;
    QString nodeTip(const MapNode &n) const;
    static const char *queueColor(int state);
    static Shape queueShape(int state);
    void drawAnswers(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void drawTree(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void drawSearches(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void keepSizes(QSplitter *s, const QString &name, const QList<int> &sizes);

    NetworkMap m_map;
    MapHistory m_history;
    QElapsedTimer m_since;                   // since the map came
    QHash<QString, QString> m_rowOf;         // user -> the row of a connection
    QPointer<MapPane> m_answersPane;
    QPointer<MapCanvas> m_answers, m_tree, m_searches;
};

// ------------------------------------------------------------------------------------------------ the list
QString SoulseekView::kindText(const NetRow &r)
{
    if (r.hasServer || r.node.kind == sm::Server) return tr("Server");
    if (r.node.kind == sm::Parent || r.node.kind == sm::BranchTop) return tr("Search tree");
    switch (r.node.state) {
    case sm::Candidate: return tr("Search tree");
    case sm::FileStarting: case sm::FileIn: case sm::FileOut: return tr("File");
    default: return tr("Messages");
    }
}

QString SoulseekView::openedText(const NetRow &r)
{
    if (!r.hasNode || r.node.kind == sm::Server || r.node.kind == sm::BranchTop) return QString();
    const bool server = r.node.extra.value(sm::extra::ThroughServer).toBool();
    //: Networks page, Soulseek: who opened a connection. "through the server": the server passed the wish on
    if (r.node.inbound) return server ? tr("they called, through the server") : tr("they called");
    return server ? tr("we called, through the server") : tr("we called");
}

QString SoulseekView::purposeText(const NetRow &r)
{
    if (r.hasServer) return r.server.state == ConnState::Connected ? tr("your login and your searches") : ServerModel::serverStatusText(r.server);
    const MapNode &n = r.node;
    if (n.kind == sm::BranchTop) return tr("the top of your branch, not connected to you");
    const QVariant level = n.extra.value(sm::extra::Level);
    QString t;
    switch (n.state) {
    case sm::Opening: t = tr("being opened"); break;
    case sm::Searches: t = tr("brings you the searches of others, level %1").arg(level.toInt()); break;
    case sm::Candidate: t = level.isValid() ? tr("may bring you the searches of others, level %1").arg(level.toInt()) : tr("may bring you the searches of others"); break;
    case sm::FileStarting: t = tr("a file is about to start"); break;
    case sm::FileIn: t = tr("sends you %1").arg(n.extra.value(sm::extra::File).toString()); break;
    case sm::FileOut: t = tr("gets %1 from you").arg(n.extra.value(sm::extra::File).toString()); break;
    case sm::AnsweredYou: t = tr("answered your search"); break;
    case sm::YourAnswer: t = tr("gets your answer to a search"); break;
    case sm::AboutFiles: t = tr("messages about files you exchange"); break;
    default: t = tr("messages"); break;
    }
    //: Networks page, Soulseek. %1: what a connection is for ("answered your search"). The user's name is only claimed
    return n.extra.value(sm::extra::Claimed).toBool() ? tr("%1, name not checked").arg(t) : t;
}

QColor SoulseekView::rowColor(const NetRow &r)
{
    if (r.hasServer) return QColor();        // by its state
    if (r.node.kind == sm::BranchTop) return color(keys::colors::TransferComplete);
    switch (r.node.state) {
    case sm::Searches: case sm::FileIn: case sm::FileOut: return color(keys::colors::Available);
    case sm::Opening: case sm::Candidate: case sm::FileStarting: return color(keys::colors::TransferConnecting);
    default: return QColor();
    }
}

QString SoulseekView::openFor(const NetRow &r) const
{
    if (!r.hasNode || r.node.since <= 0) return QString();
    return fmt::etaText(int(qBound(qint64(0), (now() - r.node.since) / 1000, qint64(INT_MAX))));
}

QList<RowColumn> SoulseekView::columns() const
{
    const auto column = [](const QString &title, int width, std::function<QString(const NetRow &)> text) {
        RowColumn c;
        c.title = title;
        c.width = width;
        c.text = std::move(text);
        c.color = &SoulseekView::rowColor;
        return c;
    };
    RowColumn address = columns::address(134);
    address.color = &SoulseekView::rowColor;
    RowColumn what = column(tr("What for"), 220, &SoulseekView::purposeText);
    what.fill = true;
    RowColumn open = column(tr("Open for"), 76, [this](const NetRow &r) { return openFor(r); });
    open.right = true;
    open.sort = [](const NetRow &r) { return QVariant(r.hasNode && r.node.since > 0 ? -r.node.since : qint64(1)); };
    return {column(tr("User"), 104, &SoulseekView::userOf), column(tr("Kind"), 72, &SoulseekView::kindText), address,
            column(tr("Opened"), 156, &SoulseekView::openedText),
            column(tr("Obfuscated"), 68, [](const NetRow &r) { return r.hasNode && r.node.extra.value(sm::extra::Obfuscated).toBool() ? tr("yes") : QString(); }),
            what, open};
}

QString SoulseekView::headerWords(const NetworkMap &map) const
{
    QStringList l;
    const QVariant files = map.figures.value(sm::figure::Files);
    if (files.isValid()) {
        const int n = files.toInt();
        //: Networks page, Soulseek. %1: "187 files"; %n: folders. What the server was told
        l << tr("%1 in %n folder(s) told to the server", nullptr, map.figures.value(sm::figure::Folders).toInt())
                 .arg(QObject::tr("%1 file(s)", nullptr, n).arg(fmt::number(n)));
    }
    if (map.figures.value(sm::figure::Reached).toBool()) l << tr("others can reach you");
    return l.join(QStringLiteral(", "));
}

// ------------------------------------------------------------------------------------------------ the panes
void SoulseekView::keepSizes(QSplitter *s, const QString &name, const QList<int> &sizes)
{
    s->setObjectName(name);
    const QByteArray st = core()->settings()->value(keys::ui::splitterKey(name)).toByteArray();
    if (st.isEmpty() || !s->restoreState(st)) s->setSizes(sizes);
    connect(s, &QSplitter::splitterMoved, this, [this, s] { core()->settings()->setValue(keys::ui::splitterKey(s->objectName()), s->saveState()); });
}

QWidget *SoulseekView::createPanes(QWidget *parent)
{
    auto *all = new ProportionalSplitter(Qt::Horizontal, parent);
    m_answers = new MapCanvas;
    m_answers->setObjectName(QStringLiteral("mapAnswers_soulseek"));
    m_answers->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { drawAnswers(p, r, h); });
    m_answersPane = new MapPane(tr("Who answered your last search"), m_answers, all);
    QList<LegendEntry> queues;
    for (const int q : {sm::FreeSlot, sm::ShortQueue, sm::LongQueue})
        queues << LegendEntry{QString::fromLatin1(queueColor(q)),
                              q == sm::FreeSlot ? tr("free slot") : q == sm::ShortQueue ? tr("short queue") : tr("%1 or more waiting").arg(sm::kLongQueue),
                              queueShape(q)};
    m_answersPane->setLegend(queues);

    auto *side = new ProportionalSplitter(Qt::Vertical, all);
    m_tree = new MapCanvas;
    m_tree->setObjectName(QStringLiteral("mapTree_soulseek"));
    m_tree->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { drawTree(p, r, h); });
    auto *tree = new MapPane(tr("Your place in the search tree"), m_tree, side);
    tree->setLegend({{QString(keys::colors::Available), tr("connected"), Shape::Full},
                     {QString(keys::colors::TransferComplete), tr("known by name"), Shape::Ring}});
    m_searches = new MapCanvas;
    m_searches->setObjectName(QStringLiteral("mapSearches_soulseek"));
    m_searches->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { drawSearches(p, r, h); });
    auto *searches = new MapPane(tr("Searches of others per second"), m_searches, side);
    searches->setLegend({{QString(keys::colors::TransferComplete), tr("passed to you")}, {QString(keys::colors::Available), tr("you had files")}});

    all->addWidget(m_answersPane);
    all->addWidget(side);
    side->addWidget(tree);
    side->addWidget(searches);
    keepSizes(side, QStringLiteral("networkMap_soulseek_side"), {S(170), S(120)});
    keepSizes(all, QStringLiteral("networkMap_soulseek"), {S(600), S(400)});
    addCanvas(m_answers);
    addCanvas(m_tree);
    addCanvas(m_searches, false);
    return all;
}

void SoulseekView::showMap(const NetworkMap &map, const MapHistory &history)
{
    m_map = map;
    m_history = history;
    m_since.restart();
    m_rowOf.clear();
    for (const MapNode &n : map.nodes)
        if ((n.kind == sm::Connection || n.kind == sm::Parent) && !n.name.isEmpty() && !m_rowOf.contains(n.name)) m_rowOf.insert(n.name, n.id);
    if (!m_answers) return;
    const bool on = core()->network()->isEnabled(Net::Soulseek);   // else the frame's sentence stays
    const bool in = map.figures.contains(sm::figure::UserName);
    if (map.runs.isEmpty()) {
        m_answersPane->setCaption(tr("Who answered your last search"));
        //: Networks page, in place of the picture of who answered a search
        if (on) m_answers->setMessage(tr("Search for something: the map shows who answers."));
    } else {
        //: Networks page, the caption of a picture. %1: the user's search words. A larger dot: more files
        m_answersPane->setCaption(tr("Who answered \"%1\" (size: files that fit)").arg(fmt::elide(map.runs.first().subject, m_answersPane->fontMetrics(), S(170))));
    }
    if (on && !in) m_tree->setMessage(coreText(QStringLiteral("Not logged in to Soulseek")));
    for (MapCanvas *c : {m_answers.data(), m_tree.data(), m_searches.data()}) c->refresh();
}

const char *SoulseekView::queueColor(int state)
{
    return state == sm::FreeSlot ? keys::colors::Available.data() : state == sm::LongQueue ? keys::colors::TransferError.data() : keys::colors::TransferConnecting.data();
}

Shape SoulseekView::queueShape(int state) { return state == sm::FreeSlot ? Shape::Full : state == sm::LongQueue ? Shape::Square : Shape::Ring; }

QString SoulseekView::nodeTip(const MapNode &n) const
{
    NetRow r;
    r.id = n.id;
    r.hasNode = true;
    r.node = n;
    QStringList l{shownUser(n.name), purposeText(r)};
    if (!n.address.isEmpty()) l << shownAddress(n.address);
    const QString how = openedText(r), open = openFor(r);
    if (!how.isEmpty()) l << how;
    //: a connection. %1: "22 min"
    if (!open.isEmpty()) l << tr("Open for %1").arg(open);
    return l.join(QLatin1Char('\n'));
}

// ------------------------------------------------------------------------------------- who answered
namespace {
constexpr double kSlowest = 10.0 * 1024, kFastest = 100.0 * 1024 * 1024;

QString axisRate(qint64 v)                   // "10 KB/s", not "10.0 KB/s"
{
    static const QRegularExpression zeros(QStringLiteral("[.,]0+(?!\\d)"));
    return fmt::rate(v).remove(zeros);
}
}

void SoulseekView::drawAnswers(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    if (m_map.runs.isEmpty()) return;
    const MapRun &run = m_map.runs.first();
    const QFontMetrics fm(p.font());
    const int line = fm.height();
    const QColor text = color(keys::colors::GraphText), grid = color(keys::colors::ListGrid);

    // in words, above the picture
    //: Networks page, Soulseek: users who answered a search, and how many files of theirs fit
    QString sum = tr("Users who answered: %1, files that fit: %2").arg(fmt::number(run.answered), fmt::number(run.results));
    const int nothing = m_map.figures.value(sm::figure::NothingFits).toMap().value(run.id).toInt();
    //: ... %1: users whose answer had no file that fits
    if (nothing > 0) sum += QStringLiteral(", ") + tr("with nothing that fits: %1").arg(fmt::number(nothing));
    int y = r.top() + S(2);
    p.setPen(text);
    const int room = r.width() - S(8);
    draw::text(&p, QRect(r.left() + S(4), y, room, line), Qt::AlignLeft, fmt::elide(sum, fm, room));
    hits << MapHit{QString(), QRectF(r.left() + S(4), y, qMin(room, fm.horizontalAdvance(sum)), line), sum};
    y += line;
    if (run.stepsLeftOut > 0) {
        //: ... the list of results was full, so later answers were not read
        const QString cut = tr("You see who came first. Later answers that are not in the picture: %1").arg(fmt::number(run.stepsLeftOut));
        p.setPen(color(keys::colors::TransferConnecting));
        draw::text(&p, QRect(r.left() + S(4), y, room, line), Qt::AlignLeft, fmt::elide(cut, fm, room));
        hits << MapHit{QString(), QRectF(r.left() + S(4), y, qMin(room, fm.horizontalAdvance(cut)), line), cut};
        y += line;
    }

    // up: the speed they report, in decades; those who report none stand on a line of their own
    const QList<qint64> speeds{10 * 1024, 100 * 1024, 1024 * 1024, 10 * 1024 * 1024, 100 * 1024 * 1024};
    //: Networks page, Soulseek: beside the line of the users whose program reports no speed
    const QString untold = tr("not told");
    int axisW = fm.horizontalAdvance(untold);
    for (const qint64 v : speeds) axisW = qMax(axisW, fm.horizontalAdvance(axisRate(v)));
    axisW += S(8);
    const int lane = qMax(line, S(18));
    const QRect plot(r.left() + axisW, y + S(10), r.width() - axisW - S(14), r.bottom() - y - S(10) - line - S(4) - lane);
    if (plot.width() < S(40) || plot.height() < S(30)) return;
    const auto yOf = [&](double v) {
        const double share = (std::log(qBound(kSlowest, v, kFastest)) - std::log(kSlowest)) / (std::log(kFastest) - std::log(kSlowest));
        return plot.bottom() - share * (plot.height() - 1);
    };
    int lastLabel = INT_MAX;
    for (const qint64 v : speeds) {
        const int at = int(yOf(double(v)));
        p.setPen(QPen(grid, uiLine()));
        p.drawLine(plot.left(), at, plot.right(), at);
        if (lastLabel - at < line) continue;
        lastLabel = at;
        p.setPen(text);
        draw::text(&p, QRect(r.left(), at - line / 2, axisW - S(4), line), Qt::AlignRight, axisRate(v));
    }
    const int untoldY = plot.bottom() + lane - S(4);
    p.setPen(QPen(grid, uiLine(), Qt::DotLine));
    p.drawLine(plot.left(), untoldY, plot.right(), untoldY);
    p.setPen(color(keys::colors::InactiveText));
    draw::text(&p, QRect(r.left(), untoldY - line / 2, axisW - S(4), line), Qt::AlignRight, untold);

    // across: seconds since the server got the search
    qint64 last = 0;
    int most = 1;
    for (const MapStep &s : run.steps) {
        last = qMax(last, s.answered - run.started);
        most = qMax(most, s.results);
    }
    const int seconds = last <= 25000 ? 25 : 100, step = seconds == 25 ? 5 : 20;
    const auto xOf = [&](double sec) { return plot.left() + qBound(0.0, sec / seconds, 1.0) * (plot.width() - 1); };
    int free = r.left();
    p.setPen(text);
    for (int s = 0; s <= seconds; s += step) {
        const QString t = fmt::etaText(s);
        const int w = fm.horizontalAdvance(t) + S(2), at = qMin(int(xOf(s)) - w / 2, r.right() - w);
        if (at < free) continue;
        draw::text(&p, QRect(at, r.bottom() - line, w, line), Qt::AlignHCenter, t);
        free = at + w + S(6);
    }

    // the dots, the large ones first so that they cover none
    QList<const MapStep *> steps;
    for (const MapStep &s : run.steps) steps << &s;
    std::stable_sort(steps.begin(), steps.end(), [](const MapStep *a, const MapStep *b) { return a->results > b->results; });
    mapdraw::Labels labels(&p, plot.adjusted(0, -S(8), S(8), lane));
    QList<QPair<QRectF, QString>> named;
    for (const MapStep *s : std::as_const(steps)) {
        const qint64 speed = s->extra.value(sm::answer::Speed).toLongLong();
        const int waiting = s->extra.value(sm::answer::Waiting).toInt();
        const double sec = qMax<qint64>(0, s->answered - run.started) / 1000.0;
        const QPointF at(xOf(sec), speed > 0 ? yOf(double(speed)) : untoldY);
        const double size = mapdraw::sizeOf(s->results, most, S(6), S(17));
        const QColor c = color(QString::fromLatin1(queueColor(s->state)));
        const Shape shape = queueShape(s->state);
        mapdraw::dot(&p, at, size + 2 * uiLine(), color(keys::colors::GraphBackground), shape == Shape::Square ? Shape::Square : Shape::Full);
        const QRectF area = mapdraw::dot(&p, at, size, c, shape);
        labels.block(area);
        if (s->state == sm::FreeSlot && named.size() < 8) named << qMakePair(area, shownUser(s->node));
        QStringList tip{shownUser(s->node)};
        //: Networks page, Soulseek: a user who answered a search. %1: seconds, "2.3"
        tip << tr("Answered after %1 s").arg(QString::number(sec, 'f', 1).replace(QLatin1Char('.'), fmt::decimalPoint()));
        tip << tr("Files that fit: %1").arg(fmt::number(s->results));
        //: ... %1: "1.25 MB/s": what the other program reports, not a measurement
        tip << (speed > 0 ? tr("Says its speed is %1").arg(fmt::rate(speed)) : tr("Does not say its speed"));
        tip << (s->state == sm::FreeSlot ? tr("Says it has a free slot") : tr("Says no slot is free, waiting: %1").arg(fmt::number(waiting)));
        hits << MapHit{m_rowOf.value(s->node), area, tip.join(QLatin1Char('\n'))};
    }
    if (!hideAddresses())
        for (const auto &n : std::as_const(named)) labels.put(n.first, fmt::elide(n.second, fm, S(120)), text);
}

// ------------------------------------------------------------------------------------- the search tree
void SoulseekView::drawTree(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const MapNode *server = nullptr, *parent = nullptr, *top = nullptr;
    int candidates = 0;
    for (const MapNode &n : m_map.nodes) {
        if (n.kind == sm::Server) server = &n;
        else if (n.kind == sm::Parent) parent = &n;
        else if (n.kind == sm::BranchTop) top = &n;
        else if (n.state == sm::Candidate) ++candidates;
    }
    const QFontMetrics fm(p.font());
    const int line = fm.height();
    const QColor text = color(keys::colors::GraphText), good = color(keys::colors::Available), you = color(keys::colors::TransferConnecting),
                 known = color(keys::colors::TransferComplete), gray = color(keys::colors::InactiveText);
    const double big = S(11);

    const QString user = m_map.figures.value(sm::figure::UserName).toString();
    //: Networks page, the user's own place in a picture. %1: the user's name on the network
    const QString youText = hideAddresses() || user.isEmpty() ? tr("You") : tr("You (%1)").arg(user);
    //: Networks page, Soulseek: the server in the picture of the search tree
    const QString serverText = tr("server");
    const int serverX = r.right() - qMax(fm.horizontalAdvance(serverText) / 2 + S(8), S(30));

    // the levels: the top, those between (not known), our parent, we
    const int level = parent ? qMax(1, m_map.figures.value(sm::figure::Level).toInt()) : 0;
    QString words;
    if (!parent) {
        //: Networks page, Soulseek, under the picture of the search tree
        if (source() == sm::NotAsked) words = tr("You share no files, so the searches of others are not asked for.");
        else if (source() == sm::FromServer) words = tr("You have no parent now: the server sends you the searches of others itself.");
        else words = tr("You have no parent now, and no searches of others reach you: nobody finds your files by a search.");
        //: ... %1: a number of users
        if (candidates > 0) words += QLatin1Char(' ') + tr("Possible parents being tried: %1.").arg(candidates);
    }
    const QRect wordsArea = words.isEmpty() ? QRect() : fm.boundingRect(QRect(0, 0, r.width() - S(12), r.height()), Qt::TextWordWrap | Qt::AlignLeft, words);
    const QRect area(r.left(), r.top() + S(4), r.width(), r.height() - S(8) - (words.isEmpty() ? 0 : wordsArea.height() + S(4)));
    if (!words.isEmpty()) {
        p.setPen(text);
        p.drawText(QRect(r.left() + S(6), area.bottom() + S(4), r.width() - S(12), wordsArea.height() + S(2)), Qt::TextWordWrap | Qt::AlignLeft, words);
        hits << MapHit{QString(), QRectF(r.left() + S(6), area.bottom() + S(4), r.width() - S(12), wordsArea.height()), words};
    }

    struct Row { int level; const MapNode *node; };       // node null: not known, or we (the last one)
    QList<Row> rows;
    int unknownFrom = -1, unknownTo = -1;
    bool leftOut = false;
    if (parent) {
        const int fits = qMax(3, area.height() / qMax(line, S(14)));
        const int first = top || level < 2 ? 1 : 0;       // the first level nobody told us of
        if (top) rows << Row{0, top};
        const int unknown = qMax(0, level - 1 - first), shown = qMin(unknown, qMax(1, fits - 2 - int(rows.size())));
        leftOut = shown < unknown;
        if (unknown > 0) {
            unknownFrom = first;
            unknownTo = level - 2;
        }
        for (int i = 0; i < shown; ++i) rows << Row{leftOut ? -1 : first + i, nullptr};
        rows << Row{level - 1, parent};
    }
    rows << Row{level, nullptr};
    const int pitch = qMin(S(30), area.height() / int(rows.size()));
    const int y0 = area.top() + (area.height() - pitch * int(rows.size())) / 2 + pitch / 2;
    const int levelW = parent ? fm.horizontalAdvance(tr("level %1").arg(level)) + S(10) : 0;
    const int x = parent ? r.left() + S(4) + levelW + S(16) : r.left() + qMax(S(40), r.width() / 4);
    const auto at = [&](int i) { return QPointF(x, y0 + i * pitch); };
    const QPointF me = at(int(rows.size()) - 1);
    const QPointF srv(serverX, parent ? area.top() + area.height() * 2 / 5 : me.y());

    // lines first
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    if (server) {
        p.setPen(QPen(good, qMax(1, S(1))));
        p.drawLine(srv, me);
        if (parent) {                                     // the server gives the searches to the top of each branch
            p.setPen(QPen(gray, uiLine(), Qt::DashLine));
            p.drawLine(srv, at(0));
        }
    }
    for (int i = 0; i + 1 < rows.size(); ++i) {
        const bool ours = i + 2 == rows.size();
        p.setPen(ours ? QPen(good, S(2)) : QPen(gray, uiLine(), Qt::DashLine));
        p.drawLine(at(i), at(i + 1));
    }
    p.restore();

    const int nameX = x + S(12), nameW = qMax(0, serverX - S(22) - nameX);
    const auto name = [&](int i, const QString &t, const QColor &c) {
        const QString shown = fmt::elide(t, fm, nameW);
        const QRect a(nameX, int(at(i).y()) - line / 2, fm.horizontalAdvance(shown) + S(2), line);
        p.fillRect(a, color(keys::colors::GraphBackground));   // a line may pass behind it
        p.setPen(c);
        draw::text(&p, a, Qt::AlignLeft, shown);
    };
    int unknownRow = -1, unknownRows = 0;
    for (int i = 0; i < rows.size(); ++i) {
        const Row &w = rows.at(i);
        const bool last = i + 1 == rows.size();
        if (parent && w.level >= 0) {
            p.setPen(gray);
            draw::text(&p, QRect(r.left() + S(4), int(at(i).y()) - line / 2, levelW, line), Qt::AlignLeft, tr("level %1").arg(w.level));
        }
        if (last) {
            const QRectF a = mapdraw::dot(&p, me, big, you, Shape::Full);
            name(i, youText, you);
            QStringList tip{youText};
            if (parent) tip << tr("Level %1 of the search tree. You pass nothing on: nobody is below you").arg(level);
            const QString shares = headerWords(m_map);
            if (!shares.isEmpty()) tip << shares;
            hits << MapHit{QString(), a, tip.join(QLatin1Char('\n'))};
        } else if (w.node) {
            const bool isParent = w.node == parent;
            const QRectF a = mapdraw::dot(&p, at(i), big, isParent ? good : known, isParent ? Shape::Full : Shape::Ring);
            name(i, shownUser(w.node->name), text);
            hits << MapHit{w.node->id, a, nodeTip(*w.node)};
        } else {
            const QRectF a = mapdraw::dot(&p, at(i), S(7), gray, Shape::SquareRing);
            hits << MapHit{QString(), a, tr("Between the top and your parent: not known to us")};
            if (unknownRow < 0) unknownRow = i;
            ++unknownRows;
        }
    }
    if (unknownRows > 0)
        name(unknownRow + (unknownRows - 1) / 2, leftOut ? tr("levels %1 to %2: not known to us").arg(unknownFrom).arg(unknownTo) : tr("not known to us"), gray);
    if (server) {
        const QRectF a = mapdraw::dot(&p, srv, S(15), good, Shape::Square);
        p.setPen(text);
        const int w = fm.horizontalAdvance(serverText) + S(4);
        draw::text(&p, QRect(serverX - w / 2, int(a.bottom()) + S(2), w, line), Qt::AlignHCenter, serverText);
        QStringList tip{shownAddress(server->address), tr("your login and your searches")};
        NetRow row;
        row.hasNode = true;
        row.node = *server;
        const QString open = openFor(row);
        if (!open.isEmpty()) tip << tr("Open for %1").arg(open);
        hits << MapHit{server->id, a, tip.join(QLatin1Char('\n'))};
    }
}

// ------------------------------------------------------------------------------------- the searches of others
void SoulseekView::drawSearches(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    // the values are sums of 10 seconds
    mapdraw::history(&p, r, m_history, {{QString(sm::counter::Passed), QString(keys::colors::TransferComplete), 1000.0 / m_history.stepMs},
                                        {QString(sm::counter::Matched), QString(keys::colors::Available), 1000.0 / m_history.stepMs}});
    qint64 sums[2] = {0, 0};
    int i = 0;
    for (const QLatin1StringView k : {sm::counter::Passed, sm::counter::Matched}) {
        const QList<qint64> values = m_history.values.value(k);
        for (const qint64 v : values) sums[i] += qMax<qint64>(0, v);
        ++i;
    }
    hits << MapHit{QString(), QRectF(r),
                   //: Networks page, Soulseek: numbers of the chart "Searches of others per second"
                   tr("Searches of others in the last hour: %1").arg(fmt::number(sums[0])) + QLatin1Char('\n')
                       + tr("You had files for: %1").arg(fmt::number(sums[1]))};
}

NetworkView *createSoulseekView(NetworkTab *tab)
{
    return new SoulseekView(tab);
}

} // namespace mx::ui

#include "view_soulseek.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "Web" of the Networks page (docs/designs/network-maps/web.md): when each index answered the last
// search, what only it had, how it did in the last day, and the list of the indexes.
#include "ui/pages/maps/network_view.h"

#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QLocale>
#include <QtCore/QTimer>
#include <QtGui/QPainter>
#include <QtWidgets/QMenu>

#include <algorithm>

#include "mx/maps/web_map.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/widgets.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_draw.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/networks/network_tab.h"

namespace mx::ui {

namespace {
namespace wm = mx::webmap;
using mapdraw::Shape;

const QString kGood = keys::colors::Available, kBad = keys::colors::TransferError, kOther = keys::colors::TransferComplete,
              kBreak = keys::colors::TransferConnecting, kIdle = keys::colors::InactiveText;

QString resultsText(int n) { return coreText(typedNoun(n, QStringLiteral("result"))); }

// "0.42 s", for the axis with as few places as the step needs
QString secondsText(double ms, int places = 2)
{
    //: a time in seconds, "0.42 s"
    return QObject::tr("%1 s").arg(QString::number(ms / 1000.0, 'f', places).replace(QLatin1Char('.'), fmt::decimalPoint()));
}
}

class WebView : public NetworkView {
    Q_OBJECT
public:
    explicit WebView(NetworkTab *tab) : NetworkView(tab)
    {
        m_taken.start();
        // "3 min ago" gets older without a change of the map: the list is drawn again now and then
        auto *t = new QTimer(this);
        t->setInterval(30000);
        connect(t, &QTimer::timeout, this, [this] {
            if (this->tab()->isVisible() && !this->tab()->isPaused()) this->tab()->list()->viewport()->update();
        });
        t->start();
    }

    QList<RowColumn> columns() const override;
    QWidget *createPanes(QWidget *parent) override;
    void showMap(const NetworkMap &map, const MapHistory &history) override;
    QString headerWords(const NetworkMap &map) const override;
    void extendMenu(QMenu *menu, const QList<NetRow> &rows) override;

private:
    enum RowState { NoAnswerYet, Answers, Fails, Off, NetworkOff };
    static RowState stateOf(const NetRow &r);
    static QString stateText(const NetRow &r);
    qint64 now() const { return m_map.taken > 0 ? m_map.taken + m_taken.elapsed() : QDateTime::currentMSecsSinceEpoch(); }
    QString agoText(qint64 when) const;
    QString nextTryText(qint64 when) const;

    const MapRun *run() const { return m_map.runs.isEmpty() ? nullptr : &m_map.runs.first(); }
    bool hasNode(const QString &id) const;
    static QString nameOf(const MapStep &s);
    static QString failText(const MapStep &s);         // the short words of the picture
    static QString endText(const MapStep &s);
    QString stepTip(const MapRun &r, const MapStep &s) const;
    void paintSearch(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void paintResults(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void paintDay(QPainter &p, const QRect &r, QList<MapHit> &hits) const;

    NetworkMap m_map;
    QElapsedTimer m_taken;                              // since showMap()
    QList<QSplitter *> m_unsized;                       // no size kept from before: the usual ones at the first map
    MapPane *m_searchPane = nullptr, *m_dayPane = nullptr;
    MapCanvas *m_search = nullptr, *m_results = nullptr, *m_day = nullptr;
};

// --------------------------------------------------------------------------------------------- list

WebView::RowState WebView::stateOf(const NetRow &r)
{
    // servers() says at once what a click changed, the map up to a second later
    if (r.hasServer && r.server.state == ConnState::Disconnected)
        return r.hasNode ? Off : NetworkOff;            // without a map the network is off, and so is every row
    if (!r.hasNode)
        return r.server.state == ConnState::Connected ? Answers : r.server.state == ConnState::Error ? Fails : NoAnswerYet;
    switch (r.node.state) {
    case wm::Answers: return Answers;
    case wm::Fails: return !r.hasServer || r.server.state == ConnState::Error ? Fails : NoAnswerYet;
    default: return NoAnswerYet;
    }
}

QString WebView::stateText(const NetRow &r)
{
    switch (stateOf(r)) {
    case Answers: return QObject::tr("Ready");
    case Fails: {
        const TypedText why = wm::reasonOf(r.node.extra);
        //: a web search index that does not work. %1: why ("HTTP 403, refused by the site")
        return why.isEmpty() ? tr("Fails") : tr("Fails: %1").arg(coreText(why));
    }
    case Off: return tr("Switched off");
    case NetworkOff: return tr("Not used");
    case NoAnswerYet: break;
    }
    //: a web search index that is on and was not asked since OctoMX started
    return tr("No answer yet");
}

QString WebView::agoText(qint64 when) const
{
    const qint64 s = qMax<qint64>(0, now() - when) / 1000;
    // whole minutes: the list is drawn again every half minute, not every second
    //: Networks page. %1: a time such as "3 h 12 min"
    return s < 60 ? tr("just now") : s < 3600 ? tr("%1 min ago").arg(s / 60) : tr("%1 ago").arg(fmt::etaText(int(qMin<qint64>(s, 1000000000))));
}

QString WebView::nextTryText(qint64 when) const
{
    const qint64 ms = when - now(), s = ms / 1000;
    //: Networks page: when an index that failed is asked again. %1: a time such as "3 h 12 min"
    return ms <= 0 ? tr("now") : s < 3600 ? tr("in %1 min").arg((ms + 59999) / 60000) : tr("in %1").arg(fmt::etaText(int(qMin<qint64>(s, 1000000000))));
}

QList<RowColumn> WebView::columns() const
{
    // an index that is switched off is gray, not red like one that fails
    auto gray = [](const NetRow &r) {
        const RowState s = stateOf(r);
        return s == Off || s == NetworkOff ? color(kIdle) : QColor();
    };
    auto number = [&gray](const QString &title, int width, auto text, auto value) {
        RowColumn c;
        c.title = title;
        c.width = width;
        c.right = true;
        c.text = text;
        c.sort = [value](const NetRow &r) { return QVariant(value(r)); };
        c.color = gray;
        return c;
    };
    RowColumn name = columns::name(130), address = columns::address(170), state = columns::state(200);
    name.color = address.color = state.color = gray;
    state.text = &WebView::stateText;
    auto ms = [](const NetRow &r) -> qint64 { return stateOf(r) == Answers ? r.node.answerMs : -1; };
    auto count = [](const NetRow &r) -> qint64 { return r.hasNode ? r.node.extra.value(wm::LastCount, -1).toInt() : -1; };
    auto heard = [](const NetRow &r) -> qint64 { return r.node.heard; };
    auto next = [](const NetRow &r) -> qint64 { return stateOf(r) == Fails ? r.node.extra.value(wm::NextTry).toLongLong() : 0; };
    return {name, address, state,
            //: a column: how long the last answer of a web search index took
            number(tr("Answer Time"), 76, [ms](const NetRow &r) { return ms(r) < 0 ? QString() : tr("%1 ms").arg(fmt::number(ms(r))); }, ms),
            number(QObject::tr("Results"), 60, [count](const NetRow &r) { return count(r) < 0 ? QString() : fmt::number(count(r)); }, count),
            //: a column: when a web search index answered last
            number(tr("Last Answer"), 100, [this, heard](const NetRow &r) { return heard(r) <= 0 ? QString() : agoText(heard(r)); }, heard),
            //: a column: when a web search index that failed is asked again
            number(tr("Next Try"), 90, [this, next](const NetRow &r) { return next(r) <= 0 ? QString() : nextTryText(next(r)); }, next)};
}

void WebView::extendMenu(QMenu *menu, const QList<NetRow> &rows)
{
    QStringList ids;
    for (const NetRow &r : rows)
        if (r.hasServer && stateOf(r) == Fails) ids << r.id;
    //: menu of a web search index that fails: ask it again without waiting
    QAction *a = menu->addAction(tr("Try Now"), this, [this, ids] {
        for (const QString &id : ids) core()->network()->connectServer(Net::Web, id);   // it is on: the plugin only asks it
    });
    a->setToolTip(tr("Ask the index again now, instead of waiting for the next try"));
    a->setEnabled(!ids.isEmpty());
    selmenu::targets(a, ids);
}

QString WebView::headerWords(const NetworkMap &map) const
{
    if (map.runs.isEmpty() || map.runs.first().asked == 0)
        return {};
    const MapRun &r = map.runs.first();
    int only = 0;
    for (const MapStep &s : r.steps)
        only += s.extra.value(wm::OnlyHere).toInt();
    //: Networks page, the web search indexes. %1: "257 results", %2: a number of them
    return tr("last search: %1, %2 of them from one index only").arg(resultsText(r.results), fmt::number(only));
}

// -------------------------------------------------------------------------------------------- panes

QWidget *WebView::createPanes(QWidget *parent)
{
    auto *across = new ProportionalSplitter(Qt::Horizontal, parent);
    auto *right = new ProportionalSplitter(Qt::Vertical, across);
    m_search = new MapCanvas;
    m_results = new MapCanvas;
    m_day = new MapCanvas;
    m_search->setObjectName(QStringLiteral("mapWebSearch"));
    m_results->setObjectName(QStringLiteral("mapWebResults"));
    m_day->setObjectName(QStringLiteral("mapWebDay"));
    m_search->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { paintSearch(p, r, h); });
    m_results->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { paintResults(p, r, h); });
    m_day->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { paintDay(p, r, h); });
    for (MapCanvas *c : {m_search, m_results, m_day}) addCanvas(c);

    m_searchPane = new MapPane(tr("The last search"), m_search, across);
    auto *results = new MapPane(QObject::tr("Results"), m_results, right);
    results->setLegend({{kGood, tr("only here")}, {kOther, tr("also elsewhere")}});
    m_dayPane = new MapPane(tr("The last day"), m_day, right);
    m_dayPane->setLegend({{kGood, tr("answered")}, {kBad, tr("failed")}, {kIdle, tr("not asked")}});
    across->insertWidget(0, m_searchPane);
    right->addWidget(results);
    right->addWidget(m_dayPane);
    Settings *st = core()->settings();
    for (const auto &[split, name] : {std::pair{across, QStringLiteral("mapWeb")}, std::pair{right, QStringLiteral("mapWebRight")}}) {
        const QByteArray kept = st->value(keys::ui::splitterKey(name)).toByteArray();
        if (kept.isEmpty() || !split->restoreState(kept)) m_unsized << split;
        connect(split, &QSplitter::splitterMoved, this, [st, split = split, name = name] { st->setValue(keys::ui::splitterKey(name), split->saveState()); });
    }
    return across;
}

void WebView::showMap(const NetworkMap &map, const MapHistory &)
{
    m_map = map;
    m_taken.restart();
    // now the panes have their real size: a share set before is lost in the first small one they pass through
    for (QSplitter *s : std::as_const(m_unsized))
        s->setSizes(s->orientation() == Qt::Horizontal ? QList<int>{S(600), S(400)} : QList<int>{S(100), S(200)});
    m_unsized.clear();
    const MapRun *r = run();
    if (m_search->message().isEmpty() && !r) {         // else the network is off, which the frame said already
        m_search->setMessage(tr("Search for something: the map shows when each index answers."));
        m_results->setMessage(tr("No search yet"));
    }
    //: Networks page. %1: the user's search words
    m_searchPane->setCaption(r ? tr("Search \"%1\": when each index answered").arg(oneLine(r->subject)) : tr("The last search"));
    QList<LegendEntry> legend{{kIdle, tr("waiting")}, {kGood, tr("results")}, {kOther, tr("nothing found"), Shape::Ring}, {kBad, tr("failed"), Shape::Full}};
    if (r && std::any_of(r->steps.cbegin(), r->steps.cend(), [](const MapStep &s) { return s.state == wm::Stopped || s.state == wm::OutOfTime; }))
        legend << LegendEntry{kBreak, tr("stopped"), Shape::SquareRing};
    m_searchPane->setLegend(legend);
    const qint64 since = map.figures.value(wm::CountsSince).toLongLong();
    // nothing is kept on the disk: after a start the day is not full yet
    m_dayPane->setCaption(since > map.figures.value(wm::DayFrom).toLongLong()
                              //: how a web search index did in the last day. %1: a time of the day ("18:02")
                              ? tr("The last day, counted since %1").arg(QLocale::system().toString(QDateTime::fromMSecsSinceEpoch(since).time(), QLocale::ShortFormat))
                              : tr("The last day"));
    redraw();
}

bool WebView::hasNode(const QString &id) const
{
    return std::any_of(m_map.nodes.cbegin(), m_map.nodes.cend(), [&id](const MapNode &n) { return n.id == id; });
}

QString WebView::nameOf(const MapStep &s)
{
    const QString name = oneLine(s.extra.value(wm::Name).toString());
    return name.isEmpty() ? s.node : name;
}

QString WebView::failText(const MapStep &s)
{
    switch (s.extra.value(wm::FailureKind).toInt()) {
    case wm::Unreachable: return tr("not reachable");
    case wm::Protected: return tr("bot protection");
    case wm::Refused: return tr("refused");
    case wm::SlowDown: return tr("too many requests");
    default: return tr("failed");
    }
}

QString WebView::endText(const MapStep &s)
{
    const bool more = s.extra.value(wm::More).toBool();
    switch (s.state) {
    //: a web search index. %1: "100 results"; the index had more than OctoMX took
    case wm::Found: return more ? tr("%1, it has more").arg(resultsText(s.results)) : resultsText(s.results);
    case wm::Nothing: return tr("nothing found");
    case wm::Failed: return failText(s);
    //: a web search index. %1: "40 results"; then the search was stopped
    case wm::Stopped: return s.results > 0 ? tr("%1, then stopped").arg(resultsText(s.results)) : tr("stopped");
    //: a web search index. %1: "40 results"; then the time of the search was over
    case wm::OutOfTime: return s.results > 0 ? tr("%1, then out of time").arg(resultsText(s.results)) : tr("no answer in time");
    case wm::NotAsked:
        switch (s.extra.value(wm::NotAskedFor).toInt()) {
        case wm::SwitchedOff: return tr("not asked: switched off");
        case wm::WaitsAfterFailure: return tr("not asked: it failed before");
        default: return tr("not asked: not for this kind of file");
        }
    //: a web search index that is not done yet. %1: "40 results"
    default: return s.results > 0 ? tr("%1 so far").arg(resultsText(s.results)) : tr("waiting");
    }
}

QString WebView::stepTip(const MapRun &r, const MapStep &s) const
{
    QStringList l{nameOf(s) + QStringLiteral(": ") + endText(s)};
    const qint64 ended = s.extra.value(wm::Ended).toLongLong();
    if (s.state == wm::NotAsked) {
        const qint64 next = s.extra.value(wm::NextTry).toLongLong();
        if (next > now()) l << tr("Next try: %1").arg(nextTryText(next));
        return l.join(QLatin1Char('\n'));
    }
    if (s.asked > 0) l << tr("Asked after %1").arg(secondsText(s.asked - r.started));
    if (s.state == wm::Found && s.answered > 0) l << tr("First results after %1").arg(secondsText(s.answered - r.started));
    if (ended > 0) l << tr("Done after %1").arg(secondsText(ended - r.started));
    if (const TypedText why = wm::reasonOf(s.extra); !why.isEmpty()) l << coreText(why);
    if (s.state == wm::Found) l << tr("The time is that of whole answers, page after page. It is not a ping.");
    return l.join(QLatin1Char('\n'));
}

// one line per index: those that were asked first, each group in the order of the list
void WebView::paintSearch(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const MapRun *run = this->run();
    if (!run || run->steps.isEmpty())
        return;
    QList<const MapStep *> steps;
    for (const bool asked : {true, false})
        for (const MapStep &s : run->steps)
            if ((s.state != wm::NotAsked) == asked) steps << &s;

    const QFontMetrics fm(p.font());
    const int axisH = fm.height() + S(4);
    const int room = qMax(1, (r.height() - axisH - S(4)) / fm.height());
    const int shown = steps.size() <= room ? int(steps.size()) : qMax(1, room - 1);
    const int lines = shown < steps.size() ? shown + 1 : shown;
    const int pitch = qBound(fm.height(), (r.height() - axisH - S(4)) / lines, S(32));

    int labelW = 0, wordsW = 0;
    qint64 last = run->ended > 0 ? run->ended : m_map.taken;
    for (int i = 0; i < shown; ++i) {
        labelW = qMax(labelW, fm.horizontalAdvance(nameOf(*steps.at(i))));
        if (steps.at(i)->state != wm::NotAsked) wordsW = qMax(wordsW, fm.horizontalAdvance(endText(*steps.at(i))));
    }
    labelW = qMin(labelW, r.width() * 3 / 10);
    wordsW = qMin(wordsW, r.width() * 3 / 10);
    const int left = r.left() + S(4) + labelW + S(8), right = qMax(left + S(20), r.right() - wordsW - S(12));
    const double most = double(qMax<qint64>(100, last - run->started));
    auto xOf = [&](qint64 at) { return left + qBound(0.0, double(at - run->started) / most, 1.0) * (right - left); };

    // the axis: at most five steps of 1, 2 or 5
    const qint64 step = mapdraw::niceMax(qint64(most / 5));
    const int bottom = r.bottom() - axisH;
    int free = r.left();
    for (qint64 t = 0; t <= qint64(most); t += step) {
        const int x = int(xOf(run->started + t));
        p.setPen(QPen(color(keys::colors::ListGrid), uiLine()));
        p.drawLine(x, r.top() + S(3), x, bottom);
        const QString words = secondsText(t, step % 1000 == 0 ? 0 : step % 100 == 0 ? 1 : 2);
        const int w = fm.horizontalAdvance(words) + S(2);
        if (x - w / 2 < free) continue;
        p.setPen(color(keys::colors::GraphText));
        draw::text(&p, QRect(x - w / 2, bottom + S(2), w, fm.height()), Qt::AlignHCenter, words);
        free = x + w / 2 + S(6);
    }

    for (int i = 0; i < shown; ++i) {
        const MapStep &s = *steps.at(i);
        const QRect row(r.left(), r.top() + S(3) + i * pitch, r.width(), pitch);
        const bool asked = s.state != wm::NotAsked;
        p.setPen(color(asked ? QString(keys::colors::GraphText) : kIdle));
        draw::text(&p, QRect(r.left() + S(4), row.top(), labelW, pitch), Qt::AlignRight, fmt::elide(nameOf(s), fm, labelW));
        hits << MapHit{hasNode(s.node) ? s.node : QString(), QRectF(row).adjusted(S(2), 0, -S(2), 0), stepTip(*run, s)};
        if (!asked) {
            const int w = r.right() - left - S(4);
            draw::text(&p, QRect(left + S(4), row.top(), w, pitch), Qt::AlignLeft, fmt::elide(endText(s), fm, w));
            continue;
        }
        const qint64 ended = s.extra.value(wm::Ended).toLongLong(), end = ended > 0 ? ended : last;
        const bool rows = s.results > 0 && s.answered > 0;
        const double y = row.center().y() + 0.5, from = xOf(s.asked > 0 ? s.asked : s.heardOf), to = xOf(end);
        const double answered = rows ? xOf(s.answered) : to;
        p.fillRect(QRectF(from, y - S(1), qMax(0.0, answered - from), S(3)), color(kIdle));
        double x = to;
        if (rows) {
            const double h = qBound(S(5), pitch - S(6), S(14));
            const QRectF bar(answered, y - h / 2, qMax(double(S(3)), to - answered), h);
            p.fillRect(bar, color(kGood));
            x = bar.right();
        }
        const double mark = qMin(pitch - S(3), S(9));
        if (s.state == wm::Nothing) x = mapdraw::dot(&p, QPointF(to, y), mark, color(kOther), Shape::Ring).right();
        if (s.state == wm::Failed) x = mapdraw::dot(&p, QPointF(to, y), mark, color(kBad), Shape::Full).right();
        if (s.state == wm::Stopped || s.state == wm::OutOfTime) x = mapdraw::dot(&p, QPointF(to, y), mark, color(kBreak), Shape::SquareRing).right();
        p.setPen(color(s.state == wm::Failed ? kBad : QString(keys::colors::GraphText)));
        const int tx = int(x) + S(6), w = r.right() - tx - S(2);
        draw::text(&p, QRect(tx, row.top(), w, pitch), Qt::AlignLeft, fmt::elide(endText(s), fm, w));
    }
    if (shown < steps.size()) {
        p.setPen(color(kIdle));
        //: a picture with too little room for every row. %1: how many are left out
        draw::text(&p, QRect(r.left() + S(4), r.top() + S(3) + shown * pitch, r.width() - S(8), pitch), Qt::AlignLeft,
                   tr("and %1 more").arg(fmt::number(steps.size() - shown)));
    }
}

void WebView::paintResults(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    QList<mapdraw::Bar> bars;
    if (const MapRun *run = this->run())
        for (const MapStep &s : run->steps) {
            if (s.results <= 0) continue;
            const int only = s.extra.value(wm::OnlyHere).toInt(), noHash = s.extra.value(wm::NoHash).toInt();
            QStringList tip{nameOf(s) + QStringLiteral(": ") + resultsText(s.results),
                            tr("%1 only here, %2 also from other indexes").arg(fmt::number(only), fmt::number(s.results - only))};
            if (noHash > 0) tip << tr("%1 without a hash: they cannot be compared and count as only here").arg(fmt::number(noHash));
            if (s.extra.value(wm::More).toBool()) tip << tr("The index has more than OctoMX took");
            bars << mapdraw::Bar{nameOf(s), hasNode(s.node) ? s.node : QString(), tip.join(QLatin1Char('\n')), {only, s.results - only},
                                 {kGood, kOther}, s.extra.value(wm::More).toBool()};
        }
    if (bars.isEmpty()) {
        const bool runs = run() && run()->ended == 0;
        p.setPen(color(keys::colors::GraphText));
        p.drawText(r.adjusted(S(8), S(4), -S(8), -S(4)), Qt::AlignCenter | Qt::TextWordWrap, runs ? tr("No results yet") : tr("No index found anything"));
        return;
    }
    mapdraw::bars(&p, r, bars, false, &hits);
}

// one row per index, one field per half hour. Answered is a full field, failed the upper half, not asked a line: the
// three differ without their colours too. Before OctoMX counted there is nothing at all. The indexes that are on come
// first: with the built-in ones switched off, the rows would else go to those that have nothing to show
void WebView::paintDay(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    if (m_map.nodes.isEmpty())
        return;
    QList<const MapNode *> nodes;
    for (const bool on : {true, false})
        for (const MapNode &n : m_map.nodes)
            if ((n.state != wm::Off) == on) nodes << &n;
    const QFontMetrics fm(p.font());
    const int axisH = fm.height() + S(4), all = int(nodes.size());
    const int room = qMax(1, (r.height() - axisH - S(4)) / fm.height());
    const int shown = qMin(all, room);
    const int pitch = qBound(fm.height(), (r.height() - axisH - S(4)) / shown, S(27));
    int labelW = 0;
    for (int i = 0; i < shown; ++i) labelW = qMax(labelW, fm.horizontalAdvance(oneLine(nodes.at(i)->name)));
    labelW = qMin(labelW, r.width() * 2 / 5);
    const int left = r.left() + S(4) + labelW + S(8), width = r.right() - S(8) - left;
    if (width < wm::kFields)
        return;
    const qint64 from = m_map.figures.value(wm::DayFrom).toLongLong(), since = m_map.figures.value(wm::CountsSince).toLongLong();
    const int first = int(qBound(qint64(0), wm::fieldOf(since) - wm::fieldOf(from), qint64(wm::kFields - 1)));
    auto xOf = [&](int field) { return left + field * width / wm::kFields; };
    for (int i = 0; i < shown; ++i) {
        const MapNode &n = *nodes.at(i);
        const QRect row(r.left(), r.top() + S(3) + i * pitch, r.width(), pitch);
        const QString name = oneLine(n.name);
        p.setPen(color(n.state == wm::Off ? kIdle : QString(keys::colors::GraphText)));
        draw::text(&p, QRect(r.left() + S(4), row.top(), labelW, pitch), Qt::AlignRight, fmt::elide(name, fm, labelW));
        const QByteArray good = n.extra.value(wm::Answered).toByteArray(), bad = n.extra.value(wm::FailedCount).toByteArray();
        const int h = qBound(S(6), pitch - S(4), S(14)), top = row.top() + (pitch - h) / 2;
        int goods = 0, bads = 0;
        for (int f = first; f < wm::kFields; ++f) {
            const int g = f < good.size() ? quint8(good.at(f)) : 0, b = f < bad.size() ? quint8(bad.at(f)) : 0;
            goods += g;
            bads += b;
            const QRect cell(xOf(f), top, qMax(1, xOf(f + 1) - xOf(f) - uiLine()), h);
            if (g == 0 && b == 0) {
                p.fillRect(QRect(cell.left(), top + h / 2, cell.width(), uiLine()), color(kIdle));
                continue;
            }
            if (g > 0) p.fillRect(cell, color(kGood));
            if (b > 0) p.fillRect(QRect(cell.left(), top, cell.width(), h / 2), color(kBad));
        }
        QStringList tip{name, tr("Answered %1 times, failed %2 times in the last day").arg(fmt::number(goods), fmt::number(bads))};
        if (n.state == wm::Fails)
            if (const TypedText why = wm::reasonOf(n.extra); !why.isEmpty()) tip << tr("Fails: %1").arg(coreText(why));
        tip << tr("OctoMX also asks each index now and then by itself, to see whether it answers");
        hits << MapHit{n.id, QRectF(row).adjusted(S(2), 0, -S(2), 0), tip.join(QLatin1Char('\n'))};
    }
    const QRect under(left, r.bottom() - axisH + S(2), width, fm.height());
    p.setPen(color(keys::colors::GraphText));
    //: a chart of the last day: its left end
    draw::text(&p, under, Qt::AlignLeft, tr("24 h ago"));
    draw::text(&p, under, Qt::AlignRight, QObject::tr("now"));
    if (shown < all) {
        p.setPen(color(kIdle));
        draw::text(&p, under, Qt::AlignHCenter, tr("and %1 more").arg(fmt::number(all - shown)));
    }
}

NetworkView *createWebView(NetworkTab *tab)
{
    return new WebView(tab);
}

} // namespace mx::ui

#include "view_web.moc"

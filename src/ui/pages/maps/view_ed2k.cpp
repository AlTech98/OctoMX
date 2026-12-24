// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The tab "eD2k" of the Networks page (docs/designs/network-maps/ed2k.md): the servers by answer time and users,
// the user's files on the server we are logged in to, and what each server brought for the last search.
#include "ui/pages/maps/network_view.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtCore/QTimer>
#include <QtGui/QPainter>

#include <algorithm>
#include <cmath>

#include "mx/maps/ed2k_map.h"
#include "mx/settings_keys.h"
#include "mx/typed_text.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/plain_text.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"
#include "ui/pages/maps/map_canvas.h"
#include "ui/pages/maps/map_draw.h"
#include "ui/pages/maps/map_pane.h"
#include "ui/pages/networks/network_tab.h"

namespace mx::ui {

using namespace mx::ed2kmap;

namespace {

// claims of servers: more than this is drawn as this (the tool tip has the number)
constexpr qint64 kMostUsers = 10'000'000, kMostFiles = 1'000'000'000;
constexpr int kMostLabels = 60;      // labels that are tried: the largest servers

qint64 num(const MapNode &n, QLatin1String key) { return n.extra.value(key, -1).toLongLong(); }

QString ago(qint64 at)
{
    if (at <= 0) return {};
    const qint64 s = qMax<qint64>(0, (QDateTime::currentMSecsSinceEpoch() - at) / 1000);
    if (s < 60) return coreText(MX_TT("%1 s ago").num(s));
    if (s < 3600) return coreText(MX_TT("%1 min ago").num(s / 60));
    if (s < 48 * 3600) return coreText(MX_TT("%1 h ago").num(s / 3600));
    return fmt::dateTime(QDateTime::fromMSecsSinceEpoch(at));
}

// a server without a name is called by its address: hidden with the addresses
QString named(const QString &name, const QString &address) { return name.isEmpty() || name == address ? shownAddress(address) : oneLine(name); }
QString named(const MapNode &n) { return named(n.name, n.address); }

QString stateColorKey(int state)
{
    switch (state) {
    case LoggedIn: return keys::colors::Available;
    case Connecting: return keys::colors::TransferConnecting;
    case Answers: return keys::colors::TransferComplete;
    case NoAnswer: return keys::colors::TransferError;
    default: return keys::colors::InactiveText;
    }
}

mapdraw::Shape stateShape(int state)
{
    return state == NoAnswer ? mapdraw::Shape::Square : state == NotAsked ? mapdraw::Shape::Ring : mapdraw::Shape::Full;
}

} // namespace

class Ed2kView : public NetworkView {
    Q_DECLARE_TR_FUNCTIONS(mx::ui::Ed2kView)
public:
    explicit Ed2kView(NetworkTab *tab) : NetworkView(tab)
    {
        // "9 min ago" grows older while nothing else changes
        m_age.setInterval(30000);
        QObject::connect(&m_age, &QTimer::timeout, this, [this] {
            if (!this->tab()->isVisible() || this->tab()->isPaused()) return;
            this->tab()->list()->viewport()->update();
            redraw();
        });
    }

    QList<RowColumn> columns() const override;
    QWidget *createPanes(QWidget *parent) override;
    void showMap(const NetworkMap &map, const MapHistory &) override;
    QString headerWords(const NetworkMap &map) const override;

private:
    static QString stateWords(const MapNode &n);
    static QString stateText(const NetRow &r);
    static QString canText(const NetRow &r);
    QString nodeTip(const MapNode &n) const;
    QString filesText(bool everything) const;
    qint64 figure(QLatin1String key) const { return m_map.figures.value(key).toLongLong(); }
    void paintServers(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void paintFiles(QPainter &p, const QRect &r, QList<MapHit> &hits) const;
    void paintFound(QPainter &p, const QRect &r, QList<MapHit> &hits) const;

    NetworkMap m_map;
    MapCanvas *m_servers = nullptr, *m_files = nullptr, *m_found = nullptr;
    MapPane *m_foundPane = nullptr;
    QTimer m_age;
};

// ------------------------------------------------------------------------------------------ the list

QString Ed2kView::stateWords(const MapNode &n)
{
    switch (n.state) {
    case LoggedIn: {
        const qint64 s = n.since ? qMax<qint64>(0, (QDateTime::currentMSecsSinceEpoch() - n.since) / 1000) : 0;
        const bool low = n.extra.value(kLowId).toBool();
        if (s < 60) return low ? tr("Logged in, LowID") : tr("Logged in, HighID");
        //: the eD2k server we are logged in to. %1: a time, "3 h 12 min"
        return (low ? tr("Logged in for %1, LowID") : tr("Logged in for %1, HighID")).arg(fmt::etaText(int(qMin<qint64>(s, 1 << 30))));
    }
    case Connecting: return QObject::tr("Connecting...");
    case Answers: return tr("Answers");
    case NoAnswer: return coreText(MX_TT("No answer"));
    default: return tr("Not asked yet");
    }
}

// what went wrong at the last login and the server's own words stay where the list always had them
QString Ed2kView::stateText(const NetRow &r)
{
    if (!r.hasNode) return r.hasServer ? ServerModel::serverStatusText(r.server) : QString();
    const QString words = stateWords(r.node);
    if (!r.hasServer || r.node.state == LoggedIn || r.node.state == Connecting) return words;
    const QString more = ServerModel::serverStatusText(r.server);
    //: a server in the list. %1: "Answers" or "No answer", %2: why the last login failed, or the server's own description
    return more.isEmpty() ? words : tr("%1: %2").arg(words, more);
}

QString Ed2kView::canText(const NetRow &r)
{
    const int can = r.node.extra.value(kCan).toInt();
    QStringList l;
    //: what an eD2k server can do: connections that are scrambled against filtering
    if (can & Obfuscation) l << tr("obfuscation");
    if (can & LargeFiles) l << tr("over 4 GB");
    if (can & Compression) l << tr("compression");
    return l.join(QStringLiteral(", "));
}

QList<RowColumn> Ed2kView::columns() const
{
    // the color of a row: a server that merely is not ours is not red, one that does not answer is
    const auto rowColor = [](const NetRow &r) {
        if (!r.hasNode || (r.hasServer && r.server.state == ConnState::Error)) return QColor();
        return r.node.state == Answers ? color(keys::colors::ListText) : r.node.state == NotAsked ? color(keys::colors::InactiveText) : QColor();
    };
    const auto number = [](const QString &title, int width, auto value) {
        RowColumn c;
        c.title = title;
        c.width = width;
        c.right = true;
        c.text = [value](const NetRow &r) { const qint64 v = value(r); return v < 0 ? QString() : fmt::number(v); };
        c.sort = [value](const NetRow &r) { return QVariant(value(r)); };
        return c;
    };
    RowColumn name = columns::name(140);
    name.text = [](const NetRow &r) { return r.hasServer ? named(r.server.name, r.server.address) : named(r.node); };
    RowColumn state = columns::state(200);
    state.text = &Ed2kView::stateText;
    RowColumn ping = number(tr("Ping"), 50, [](const NetRow &r) { return qint64(r.hasNode ? r.node.answerMs : r.server.pingMs); });
    ping.text = [value = ping.sort](const NetRow &r) { const qint64 v = value(r).toLongLong(); return v < 0 ? QString() : tr("%1 ms").arg(fmt::number(v)); };
    RowColumn users = number(tr("Users"), 65, [](const NetRow &r) { return r.hasNode ? num(r.node, kUsers) : r.server.users; });
    RowColumn files = number(tr("Files"), 80, [](const NetRow &r) { return r.hasNode ? r.node.size : r.server.files; });
    RowColumn heard;
    heard.title = tr("Last answer");
    heard.width = 80;
    heard.right = true;
    heard.text = [](const NetRow &r) { return ago(r.node.heard); };
    heard.sort = [](const NetRow &r) { return QVariant(r.node.heard); };
    RowColumn can;
    //: a column: what the server can do ("obfuscation, over 4 GB")
    can.title = tr("Can");
    can.width = 150;
    can.text = &Ed2kView::canText;
    QList<RowColumn> l{name, columns::address(130), state, ping, users, files, heard, can};
    for (RowColumn &c : l) c.color = rowColor;
    return l;
}

// ----------------------------------------------------------------------------------------- the panes

QWidget *Ed2kView::createPanes(QWidget *parent)
{
    auto *across = new ProportionalSplitter(Qt::Horizontal, parent);
    m_servers = new MapCanvas;
    m_servers->setObjectName(QStringLiteral("mapServers_ed2k"));
    m_servers->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { paintServers(p, r, h); });
    auto *left = new MapPane(tr("Servers by answer time and users (size = files)"), m_servers, across);
    left->setLegend({{stateColorKey(LoggedIn), tr("logged in"), stateShape(LoggedIn)},
                     {stateColorKey(Answers), tr("answers"), stateShape(Answers)},
                     {stateColorKey(NoAnswer), tr("no answer"), stateShape(NoAnswer)},
                     {stateColorKey(NotAsked), tr("not asked yet"), stateShape(NotAsked)}});
    auto *down = new ProportionalSplitter(Qt::Vertical, across);
    m_files = new MapCanvas;
    m_files->setObjectName(QStringLiteral("mapFiles_ed2k"));
    m_files->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { paintFiles(p, r, h); });
    auto *files = new MapPane(tr("Your files on this server"), m_files, down);
    files->setLegend({{keys::colors::Available, tr("offered")}, {keys::colors::TransferConnecting, tr("waiting")},
                      {keys::colors::InactiveText, tr("not possible")}});
    m_found = new MapCanvas;
    m_found->setObjectName(QStringLiteral("mapFound_ed2k"));
    m_found->setPainter([this](QPainter &p, const QRect &r, QList<MapHit> &h) { paintFound(p, r, h); });
    m_foundPane = new MapPane(tr("Found for the last search"), m_found, down);
    m_foundPane->setLegend({{keys::colors::Available, tr("logged in (TCP)")}, {keys::colors::TransferComplete, tr("asked over UDP")}});
    down->addWidget(files);
    down->addWidget(m_foundPane);
    down->setStretchFactor(0, 2);
    down->setStretchFactor(1, 3);
    down->setSizes({S(120), S(180)});
    across->addWidget(left);
    across->addWidget(down);
    across->setStretchFactor(0, 5);
    across->setStretchFactor(1, 3);
    across->setSizes({S(620), S(380)});
    addCanvas(m_servers);
    addCanvas(m_files, false);
    addCanvas(m_found);
    m_age.start();
    return across;
}

void Ed2kView::showMap(const NetworkMap &map, const MapHistory &)
{
    m_map = map;
    const MapRun run = map.runs.value(0);
    //: eD2k map, above the bars. %1: the words of the user's last search
    m_foundPane->setCaption(map.runs.isEmpty() ? tr("Found for the last search") : tr("Found for \"%1\"").arg(oneLine(run.subject)));
    if (m_servers->message().isEmpty()) {   // else the frame says that the network is off
        const qint64 all = figure(kOffered) + figure(kWaiting) + figure(kOverLimit) + figure(kTooLarge);
        m_servers->setMessage(map.nodes.isEmpty() ? tr("The list of servers is empty.") : QString());
        m_files->setMessage(!map.figures.contains(kOffered) ? tr("Not logged in to a server: your files are offered after the login.")
                            : all == 0 ? tr("You share no files that eD2k could offer.") : QString());
        m_found->setMessage(map.runs.isEmpty() ? tr("Search for something: the map shows who answers.")
                            : run.steps.isEmpty() ? (run.ended ? tr("No server was asked.") : tr("Waiting for a server...")) : QString());
    }
    redraw();
}

QString Ed2kView::headerWords(const NetworkMap &map) const
{
    int answer = 0;
    bool low = false;
    for (const MapNode &n : map.nodes) {
        answer += n.state == Answers || n.state == LoggedIn;
        low |= n.extra.value(kLowId).toBool();
    }
    QStringList l;
    if (low) l << tr("others cannot reach you directly");
    const int all = int(map.nodes.size()) + map.nodesLeftOut;
    //: after the state of eD2k. %1: servers that answer, %n: all servers of the list
    if (all) l << tr("%1 of %n server(s) answer", nullptr, all).arg(fmt::number(answer));
    if (map.nodesLeftOut) l << tr("%1 of %2 shown").arg(fmt::number(map.nodes.size()), fmt::number(all));
    return l.join(QStringLiteral(", "));
}

// --------------------------------------------------------------------- 1: answer time across, users up

QString Ed2kView::nodeTip(const MapNode &n) const
{
    QStringList l;
    const QString name = named(n), address = shownAddress(n.address);
    l << (name == address ? name : name + QStringLiteral(", ") + address);
    const NetRow row = tab()->model()->rowAt(tab()->model()->indexOf(n.id));
    l << (row.hasServer ? stateText(NetRow{n.id, true, true, row.server, n}) : stateWords(n));
    //: a server's tool tip; the time is that of its answer to our question over UDP. %2: "9 min ago"
    if (n.answerMs >= 0) l << tr("Answer time: %1 ms, measured %2").arg(fmt::number(n.answerMs), ago(n.heard));
    else l << tr("Answer time: not measured");
    const qint64 users = num(n, kUsers), low = num(n, kLowIdUsers), soft = num(n, kSoftFiles), hard = num(n, kHardFiles);
    if (users >= 0 || n.size >= 0)
        //: numbers a server claims about itself
        l << tr("It says it has %1 users and %2 files").arg(users < 0 ? QStringLiteral("?") : fmt::number(users), n.size < 0 ? QStringLiteral("?") : fmt::number(n.size));
    if (low >= 0) l << tr("Users with a LowID: %1").arg(fmt::number(low));
    if (soft > 0 || hard > 0) l << tr("Most files of one user: %1").arg(fmt::number(soft > 0 && hard > 0 ? qMin(soft, hard) : qMax(soft, hard)));
    if (num(n, kFails) > 0) l << tr("Failed logins in a row: %1").arg(fmt::number(num(n, kFails)));
    if (const QString v = n.extra.value(kVersion).toString(); !v.isEmpty()) l << tr("Version: %1").arg(oneLine(v));
    if (n.extra.value(kFake).toBool()) l << tr("It looks like one of the known fake servers.");
    return l.join(QLatin1Char('\n'));
}

void Ed2kView::paintServers(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const QFontMetrics fm(p.font());
    // the largest first: a small dot stays visible on a large one
    QList<const MapNode *> nodes;
    bool silent = false, unmeasured = false;
    qint64 mostUsers = 1000, leastUsers = 1000, mostFiles = 1;
    int slow = 500, fast = 20;
    for (const MapNode &n : m_map.nodes) {
        nodes << &n;
        const qint64 users = num(n, kUsers);
        if (users > 0) {
            mostUsers = qMax(mostUsers, qMin(users, kMostUsers));
            leastUsers = qMin(leastUsers, users);
        }
        mostFiles = qMax(mostFiles, qMin(n.size, kMostFiles));
        if (n.answerMs >= 0) {
            slow = qMax(slow, n.answerMs);
            fast = qMin(fast, qMax(1, n.answerMs));
        } else {
            (n.state == NoAnswer ? silent : unmeasured) = true;
        }
    }
    std::stable_sort(nodes.begin(), nodes.end(), [](const MapNode *a, const MapNode *b) { return a->size > b->size; });

    const auto decade = [](double v, bool up) { const double l = std::log10(v); return up ? std::ceil(l - 1e-9) : std::floor(l + 1e-9); };
    const double yLo = decade(double(leastUsers), false), yHi = qMax(yLo + 1, decade(double(mostUsers), true));
    const double xLo = std::log10(double(fast)), xHi = std::log10(double(slow));

    const QString noAnswer = tr("no answer"), notMeasured = tr("not measured");
    const int columnW = qMin(r.width() / 5, qMax(fm.horizontalAdvance(noAnswer), fm.horizontalAdvance(notMeasured)) + S(16));
    const int columnsAt = r.right() - (int(silent) + int(unmeasured)) * columnW;
    const int axisW = fm.horizontalAdvance(fmt::number(qint64(std::pow(10, yHi)))) + S(8);
    const QRect plot(QPoint(r.left() + axisW, r.top() + fm.height() + S(4)), QPoint(columnsAt - S(4), r.bottom() - fm.height() - S(4)));
    if (plot.width() < S(30) || plot.height() < S(20)) return;
    const double most = qBound(double(S(8)), plot.height() / 6.0, double(S(44))), least = S(6);
    const QRectF in = QRectF(plot).adjusted(most / 2, most / 2, -most / 2, -most / 2);
    const auto yOf = [&](qint64 users) { return in.bottom() - (std::log10(double(qMin(users, kMostUsers))) - yLo) / (yHi - yLo) * in.height(); };
    const auto xOf = [&](int ms) { return in.left() + (std::log10(double(qMax(1, ms))) - xLo) / (xHi - xLo) * in.width(); };

    // the grid
    const QColor grid = color(keys::colors::ListGrid), text = color(keys::colors::GraphText);
    double lastY = 1e9;
    for (int e = int(yLo); e <= int(yHi); ++e) {
        const qint64 users = qint64(std::pow(10, e) + 0.5);
        const double y = yOf(users);
        if (lastY - y < fm.height() + S(4)) continue;
        lastY = y;
        p.setPen(QPen(grid, uiLine()));
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        p.setPen(text);
        draw::text(&p, QRect(r.left(), int(y) - fm.height() / 2, axisW - S(4), fm.height()), Qt::AlignRight, fmt::number(users));
    }
    const int underY = plot.bottom() + S(2);
    double lastX = -1e9;
    for (int mag = 1; mag <= 1000000; mag *= 10) {
        for (int k : {1, 2, 5}) {
            const int ms = mag * k;
            if (ms < fast || ms > slow) continue;
            const QString label = tr("%1 ms").arg(fmt::number(ms));
            const int w = fm.horizontalAdvance(label) + S(2);
            const double x = xOf(ms);
            if (x - w / 2.0 < lastX + S(6) || x + w / 2.0 > columnsAt) continue;
            lastX = x + w / 2.0;
            p.setPen(QPen(grid, uiLine()));
            p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
            p.setPen(text);
            draw::text(&p, QRect(int(x) - w / 2, underY, w, fm.height()), Qt::AlignHCenter, label);
        }
    }
    p.setPen(text);
    //: the upward axis of the servers' picture
    draw::text(&p, QRect(r.left() + S(4), r.top() + S(1), r.width() / 2, fm.height()), Qt::AlignLeft, tr("users"));
    int silentAt = columnsAt, unmeasuredAt = columnsAt + (silent ? columnW : 0);
    const auto column = [&](int x, const QString &words, const QString &key) {
        p.setPen(QPen(grid, uiLine(), Qt::DotLine));
        p.drawLine(x, r.top() + S(4), x, r.bottom() - S(4));
        p.setPen(color(key));
        draw::text(&p, QRect(x + S(2), underY, columnW - S(4), fm.height()), Qt::AlignHCenter, fmt::elide(words, fm, columnW - S(4)));
    };
    if (silent) column(silentAt, noAnswer, stateColorKey(NoAnswer));
    if (unmeasured) column(unmeasuredAt, notMeasured, stateColorKey(NotAsked));

    // the dots
    mapdraw::Labels labels(&p, r.adjusted(axisW, S(1), -S(1), -fm.height() - S(4)));
    struct Drawn { const MapNode *n; QRectF area; };
    QList<Drawn> drawn;
    const QColor back = color(keys::colors::GraphBackground);
    for (const MapNode *n : std::as_const(nodes)) {
        const qint64 users = num(*n, kUsers);
        double x;
        if (n->answerMs >= 0) {
            x = xOf(n->answerMs);
        } else {
            // beside each other in their column: the place comes from the id, so it stays
            const double share = mapdraw::angleOf({}, n->id) / (2 * M_PI);
            const int at = n->state == NoAnswer ? silentAt : unmeasuredAt;
            x = at + columnW / 2.0 + (share - 0.5) * qMax(0.0, columnW - most);
        }
        const QPointF at(x, users > 0 ? yOf(users) : in.bottom() + most / 2 - least / 2);   // users not known: on the ground
        const double size = mapdraw::sizeOf(n->size, mostFiles, least, most);
        const QColor c = color(stateColorKey(n->state));
        const mapdraw::Shape shape = stateShape(n->state);
        QRectF a = mapdraw::dot(&p, at, size, shape == mapdraw::Shape::Ring ? c : draw::mix(c, back, 0.5), shape);
        if (shape != mapdraw::Shape::Ring)
            mapdraw::dot(&p, at, size, c, shape == mapdraw::Shape::Square ? mapdraw::Shape::SquareRing : mapdraw::Shape::Ring);
        if (n->state == LoggedIn)   // the second ring: yellow when others cannot reach us through this server
            a = mapdraw::dot(&p, at, size + S(6), color(n->extra.value(kLowId).toBool() ? keys::colors::TransferConnecting : keys::colors::Available), mapdraw::Shape::Ring);
        labels.block(a);
        drawn << Drawn{n, a};
        hits << MapHit{n->id, a, nodeTip(*n)};
    }
    std::stable_partition(drawn.begin(), drawn.end(), [](const Drawn &d) { return d.n->state == LoggedIn; });
    for (int i = 0; i < qMin(int(drawn.size()), kMostLabels); ++i) {
        const MapNode &n = *drawn.at(i).n;
        labels.put(drawn.at(i).area, fmt::elide(named(n), fm, S(130)), n.state == LoggedIn ? color(stateColorKey(LoggedIn)) : text);
    }
}

// ---------------------------------------------------------------------------- 2: the files on our server

QString Ed2kView::filesText(bool everything) const
{
    const qint64 offered = figure(kOffered), waiting = figure(kWaiting), over = figure(kOverLimit), large = figure(kTooLarge);
    const QString sep = everything ? QStringLiteral("\n") : QStringLiteral(", ");
    QStringList l;
    //: the user's shared files on the eD2k server
    l << tr("%1 offered").arg(fmt::number(offered));
    if (waiting > 0) {
        const qint64 packets = (waiting + qMax<qint64>(1, figure(kPerPacket)) - 1) / qMax<qint64>(1, figure(kPerPacket));
        const int minutes = int(qMax<qint64>(1, packets * figure(kPacketEveryMs) / 60000));
        //: %1: files, %n: the minutes until the last of them is offered
        l << tr("%1 waiting (all offered in about %n minute(s))", nullptr, minutes).arg(fmt::number(waiting));
        if (everything) {
            const QString at = QLocale().toString(QDateTime::fromMSecsSinceEpoch(figure(kNextPacket)).time(), QLocale::ShortFormat);
            //: %1: files, %2: a time of day
            l << tr("One packet a minute with at most %1 files, the next at %2").arg(fmt::number(figure(kPerPacket)), at);
        }
    }
    if (over > 0) l << tr("%1 over the server's limit of %2 files").arg(fmt::number(over), fmt::number(figure(kLimit)));
    if (large > 0) l << tr("%1 too large for this server").arg(fmt::number(large));
    if (everything && figure(kCallbacks) > 0)
        //: with a LowID the server passes on that somebody wants a file
        l << tr("Asked by the server to connect to somebody: %1 times in this session").arg(fmt::number(figure(kCallbacks)));
    return l.join(sep);
}

void Ed2kView::paintFiles(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    const QFontMetrics fm(p.font());
    const qint64 counts[] = {figure(kOffered), figure(kWaiting), figure(kOverLimit) + figure(kTooLarge)};
    const QLatin1String colors[] = {keys::colors::Available, keys::colors::TransferConnecting, keys::colors::InactiveText};
    const qint64 all = counts[0] + counts[1] + counts[2];
    if (all <= 0) return;
    const QRect in = r.adjusted(S(6), S(5), -S(6), -S(3));
    const int pitch = S(11), cell = S(9);
    const int across = qMax(1, in.width() / pitch);
    // the words under the squares: as many lines as they need, but the squares keep two rows
    QString words = filesText(false);
    const auto linesFor = [&](qint64 each) {
        QString t = words;
        //: %1: a number. Under the squares that stand for the user's files
        if (each > 1) t += QLatin1Char('\n') + tr("One square = %1 files").arg(fmt::number(each));
        return t;
    };
    const auto heightOf = [&](const QString &t) { return fm.boundingRect(QRect(0, 0, in.width(), 10000), Qt::TextWordWrap, t).height(); };
    qint64 each = 1;
    QString under = linesFor(1);
    int rows = qMax(1, (in.height() - heightOf(under) - S(4)) / pitch);
    // three squares are spare: a small group still gets one of its own
    for (int guard = 0; guard < 40 && (all + each - 1) / each + (each > 1 ? 3 : 0) > qint64(rows) * across; ++guard) {
        each = mapdraw::niceMax(each + 1);
        under = linesFor(each);
        rows = qMax(1, (in.height() - heightOf(under) - S(4)) / pitch);
    }
    int at = 0;
    for (int k = 0; k < 3; ++k) {
        const qint64 squares = counts[k] > 0 ? qMax<qint64>(1, (counts[k] + each / 2) / each) : 0;
        const QColor c = color(colors[k]);
        for (qint64 i = 0; i < squares && at < rows * across; ++i, ++at)
            p.fillRect(QRect(in.left() + at % across * pitch, in.top() + at / across * pitch, cell, cell), c);
    }
    p.setPen(color(keys::colors::GraphText));
    const int top = in.top() + ((at + across - 1) / across) * pitch + S(3);
    p.drawText(QRect(in.left(), top, in.width(), qMax(0, in.bottom() - top + 1)), Qt::AlignLeft | Qt::AlignBottom | Qt::TextWordWrap, under);
    hits << MapHit{QString(), QRectF(r), filesText(true)};
}

// ------------------------------------------------------------------- 3: what each server brought

void Ed2kView::paintFound(QPainter &p, const QRect &r, QList<MapHit> &hits) const
{
    if (m_map.runs.isEmpty()) return;
    const MapRun &run = m_map.runs.first();
    const QFontMetrics fm(p.font());
    QHash<QString, const MapNode *> byId;
    for (const MapNode &n : m_map.nodes) byId.insert(n.id, &n);
    QList<MapStep> steps = run.steps;
    // ours first, then who brought most, then the silent ones, those not asked last
    const auto rank = [](const MapStep &s) { return s.extra.value(kTcp).toBool() ? 0 : s.state == StepNotAsked ? 4 : s.state == StepAsked ? 3 : s.state == StepNothing ? 2 : 1; };
    std::stable_sort(steps.begin(), steps.end(), [&](const MapStep &a, const MapStep &b) {
        return rank(a) != rank(b) ? rank(a) < rank(b) : a.results > b.results;
    });
    struct Row { QString id, name, words, tip; int results; bool tcp, dim; };
    QList<Row> rows;
    int nameW = 0, wordsW = 0;
    qint64 most = 1;
    for (const MapStep &s : std::as_const(steps)) {
        Row w;
        const MapNode *n = byId.value(s.node);
        w.id = s.node;
        w.name = n ? named(*n) : shownAddress(s.node);
        w.results = s.results;
        w.tcp = s.extra.value(kTcp).toBool();
        w.dim = s.state != StepAnswered;
        const int sent = s.extra.value(kSent).toInt();
        QString more;
        switch (s.state) {
        case StepNotAsked:
            //: a server and the user's last search
            w.words = run.ended ? tr("not asked") : tr("its turn comes");
            more = run.ended ? tr("Not asked: the search was full or ended before its turn") : tr("Not asked yet: one server a second");
            break;
        case StepAsked:
            w.words = run.ended ? tr("nothing or no answer") : tr("asked");
            //: a server that has nothing for a search over UDP does not say so
            more = !run.ended ? tr("Asked, no answer yet") : w.tcp ? tr("No answer") : tr("Nothing found or no answer: over UDP a server that has nothing may stay silent");
            break;
        case StepNothing:
            w.words = tr("nothing found");
            more = tr("It answered that it has nothing");
            break;
        default:
            //: a server's results were all sent by other servers before
            w.words = s.results == 0 ? tr("nothing new") : s.extra.value(kMore).toBool() ? tr("%1, more").arg(fmt::number(s.results)) : fmt::number(s.results);
            //: %1, %2: numbers of results of one server
            more = tr("It sent %1 results, %2 of them no server had sent before").arg(fmt::number(sent), fmt::number(s.results));
            if (s.extra.value(kMore).toBool()) more += QLatin1Char('\n') + tr("It has more than was asked for");
        }
        w.tip = w.name + QStringLiteral(", ") + (w.tcp ? tr("logged in (TCP)") : tr("asked over UDP")) + QLatin1Char('\n') + more;
        nameW = qMax(nameW, fm.horizontalAdvance(w.name));
        wordsW = qMax(wordsW, fm.horizontalAdvance(w.words));
        most = qMax<qint64>(most, w.results);
        rows << w;
    }
    const QRect in = r.adjusted(S(4), S(3), -S(4), -S(2));
    const int least = fm.height();
    int room = qMax(1, in.height() / least), shown = int(rows.size());
    if (shown > room) shown = qMax(1, room - 1);   // the last line says how many are left out
    const int pitch = qBound(least, in.height() / (shown + (shown < rows.size() ? 1 : 0)), least + S(4));
    nameW = qMin(nameW, in.width() * 2 / 5);
    // the words stand behind the bar; the longest bar ends where the longest number still fits
    const int left = in.left() + nameW + S(6);
    int numberW = 0;
    for (const Row &w : std::as_const(rows))
        if (w.results > 0) numberW = qMax(numberW, fm.horizontalAdvance(w.words));
    const int span = qMax(S(10), in.right() - left - numberW - S(6));
    const QColor text = color(keys::colors::GraphText), dim = color(keys::colors::InactiveText);
    for (int i = 0; i < shown; ++i) {
        const Row &w = rows.at(i);
        const QRect line(in.left(), in.top() + i * pitch, in.width(), pitch);
        const QColor c = color(w.tcp ? keys::colors::Available : keys::colors::TransferComplete);
        p.setPen(w.dim ? dim : w.tcp ? c : text);
        draw::text(&p, QRect(line.left(), line.top(), nameW, pitch), Qt::AlignRight, fmt::elide(w.name, fm, nameW));
        int x = left;
        if (w.results > 0) {
            const int len = qMax(uiLine(), int(double(w.results) / most * span));
            p.fillRect(QRect(left, line.top() + S(2), len, qMax(S(3), pitch - S(5))), c);
            x += len + S(4);
        }
        p.setPen(w.dim ? dim : text);
        draw::text(&p, QRect(x, line.top(), qMax(0, in.right() - x), pitch), Qt::AlignLeft, fmt::elide(w.words, fm, qMax(0, in.right() - x)));
        hits << MapHit{w.id, QRectF(line), w.tip};
    }
    if (shown < rows.size() && room > 1) {
        p.setPen(dim);
        const int rest = int(rows.size()) - shown;
        draw::text(&p, QRect(in.left(), in.top() + shown * pitch, in.width(), pitch), Qt::AlignLeft, tr("and %n more server(s)", nullptr, rest));
    }
}

NetworkView *createEd2kView(NetworkTab *tab)
{
    return new Ed2kView(tab);
}

} // namespace mx::ui

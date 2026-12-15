// SPDX-License-Identifier: GPL-3.0-or-later
// [ui-i] The download bar as a map of the file: cells to pixel columns (edge cases), the incremental
// fallback, the colours of both themes, the bar painted inside its cell over the whole column at every
// interface scale (and following the column when it is resized), the tool tip line and the roles the
// Transfers model gives.
#include <QtCore/QElapsedTimer>
#include <QtCore/QSet>

#include <array>
#include <cmath>
#include <QtCore/QRandomGenerator>
#include <QtGui/QPainter>
#include <QtGui/QStandardItemModel>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QHeaderView>

#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "ui/kit/colors.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/piece_bar.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/models/roles.h"
#include "ui/models/transfer_model.h"

using namespace mx;
using namespace mx::ui;
using namespace mx::ui::transfers;
using piecebar::Column;

namespace {

QByteArray cells(int n, char v) { return QByteArray(n, v); }

int countActive(const QVector<Column> &c)
{
    int n = 0;
    for (const Column &x : c) n += x.active;
    return n;
}

TransferInfo dl(const QString &id, TransferState st, const QString &status, qint64 done, qint64 size)
{
    TransferInfo t;
    t.id = id;
    t.name = id + QStringLiteral(".iso");
    t.state = st;
    t.statusText = mx::ShownText::untyped(status);
    t.done = done;
    t.size = size;
    return t;
}

// the x range of pixels in `row` of `img` that have colour c
QPair<int, int> spanOf(const QImage &img, int y, const QColor &c)
{
    int lo = -1, hi = -1;
    for (int x = 0; x < img.width(); ++x)
        if (QColor(img.pixel(x, y)) == c) {
            if (lo < 0) lo = x;
            hi = x;
        }
    return {lo, hi};
}

} // namespace

class TstPieceBar : public QObject {
    Q_OBJECT
private slots:
    void columnsEdgeCases();
    void singleCellVisibleAtAnyWidth();
    void incrementalFallback();
    void themeColors();
    void paintsInsideCellAtEveryScale();
    void tipLine();
    void modelRoles();
    void paintCost();
    void pictures();
    void tonesStepByStep();
    void textLegibleOverEveryPart();
    void lineWidths();
    void lineOnlyWithAMap();
    void lineClearOfThePercentage();
};

void TstPieceBar::columnsEdgeCases()
{
    // empty map, no width: nothing (the delegate then draws the incremental bar)
    QVERIFY(piecebar::columns(QByteArray(), QByteArray(), 100).isEmpty());
    QVERIFY(piecebar::columns(cells(10, 2), QByteArray(), 0).isEmpty());
    // all complete: one solid bar; nothing: the empty frame
    for (int w : {1, 7, 100, 512, 513, 1300}) {
        for (const Column &c : piecebar::columns(cells(512, 2), QByteArray(), w)) QCOMPARE(c.share, 255);
        for (const Column &c : piecebar::columns(cells(512, 0), cells(512, 0), w)) {
            QCOMPARE(c.share, 0);
            QVERIFY(!c.active);
        }
    }
    // 1 px wide: the whole file in one column, partly there unless every cell is complete
    QByteArray half = cells(512, 0);
    for (int i = 0; i < 256; ++i) half[i] = 2;
    QVector<Column> one = piecebar::columns(half, QByteArray(), 1);
    QCOMPARE(one.size(), 1);
    QVERIFY(qAbs(one[0].share - 128) <= 1);
    QByteArray almost = cells(512, 2);
    almost[511] = 0;
    QCOMPARE(piecebar::columns(almost, QByteArray(), 1)[0].share, 254);   // never full while a cell is missing
    QByteArray tiny = cells(512, 0);
    tiny[0] = 0;
    QByteArray tinyFill = cells(512, 0);
    tinyFill[0] = 1;                                                   // one verified byte somewhere
    QCOMPARE(piecebar::columns(tiny, tinyFill, 1)[0].share, 1);         // never empty while something is there
    // more cells than pixels: alternating complete / missing cells give partly-there columns
    QByteArray alt = cells(512, 0);
    for (int i = 0; i < 512; i += 2) alt[i] = 2;
    for (const Column &c : piecebar::columns(alt, QByteArray(), 100)) {
        QVERIFY(c.share > 0 && c.share < 255);
        QVERIFY(!c.active);
    }
    // wider than the map: a complete cell spans its pixels exactly, the neighbours stay empty
    QByteArray single = cells(512, 0);
    single[100] = 2;
    const QVector<Column> wide = piecebar::columns(single, QByteArray(), 1024);   // 2 px per cell
    QCOMPARE(wide[200].share, 255);
    QCOMPARE(wide[201].share, 255);
    QCOMPARE(wide[199].share, 0);
    QCOMPARE(wide[202].share, 0);
    // the fill of a cell that is not complete counts by its share
    QByteArray st = cells(4, 0), fill = cells(4, char(128));
    for (const Column &c : piecebar::columns(st, fill, 10)) QCOMPARE(c.share, 128);
    // a fill of 255 on a cell that is not complete is not "all there"
    for (const Column &c : piecebar::columns(cells(4, 1), cells(4, char(255)), 10)) {
        QVERIFY(c.share < 255);
        QVERIFY(c.active);
    }
}

void TstPieceBar::singleCellVisibleAtAnyWidth()
{
    for (int n : {1, 3, 100, 512}) {
        for (int w = 1; w <= 2000; w += (w < 64 ? 1 : 37)) {
            for (int cell : {0, n / 2, n - 1}) {
                QByteArray st = cells(n, 2);
                st[cell] = 1;
                const QVector<Column> c = piecebar::columns(st, QByteArray(), w);
                QVERIFY2(countActive(c) >= 1, qPrintable(QStringLiteral("n=%1 w=%2 cell=%3").arg(n).arg(w).arg(cell)));
                // only the pixels that cover the cell: [cell*w/n, (cell+1)*w/n] rounded outwards
                const int lo = int(qint64(cell) * w / n), hi = int((qint64(cell + 1) * w + n - 1) / n) - 1;
                for (int x = 0; x < w; ++x)
                    if (c[x].active) QVERIFY2(x >= lo && x <= qMax(lo, hi), qPrintable(QStringLiteral("n=%1 w=%2 x=%3").arg(n).arg(w).arg(x)));
            }
        }
    }
}

void TstPieceBar::incrementalFallback()
{
    QVERIFY(piecebar::incremental(50, 0).isEmpty());
    const QVector<Column> z = piecebar::incremental(0, 68);
    for (const Column &c : z) QCOMPARE(c.share, 0);
    const QVector<Column> f = piecebar::incremental(100, 68);
    for (const Column &c : f) QCOMPARE(c.share, 255);
    const QVector<Column> h = piecebar::incremental(49, 68);
    int full = 0;
    for (int x = 0; x < h.size(); ++x) {
        if (h[x].share == 255) {
            ++full;
            QVERIFY(x < 34);   // filled from the left
        }
    }
    QCOMPARE(full, 33);       // (68 * 49 + 50) / 100, as the classic bar
}

void TstPieceBar::themeColors()
{
    SimpleSettings s;
    Colors::instance()->attach(&s);
    for (const char *theme : {"dark", "light"}) {
        s.setValue(QString(keys::ui::ColorTheme), QString::fromLatin1(theme));
        QTRY_COMPARE(Colors::instance()->theme(), QByteArray(theme) == "dark" ? ColorTheme::Dark : ColorTheme::Light);
        const piecebar::Colors c = piecebar::themeColors();
        if (QByteArray(theme) == "dark") {
            QCOMPARE(c.bar, QColor(QStringLiteral("#0080ff")));      // the classic blue for "done"
            QCOMPARE(c.background, QColor(Qt::black));
            QCOMPARE(c.active, QColor(QStringLiteral("#00ff00")));   // the transferring green of the original WinMX
        } else {
            QCOMPARE(c.bar, QColor(QStringLiteral("#0050b0")));
            QCOMPARE(c.background, QColor(Qt::white));
            QCOMPARE(c.active, QColor(QStringLiteral("#2ea02e")));
        }
        // "arriving now" differs from "done" and "missing" by brightness, not only by hue; [bar-1] the tones
        // of "partly there" in tst tonesStepByStep and textLegibleOverEveryPart
        QVERIFY2(Colors::contrast(c.active, c.bar) >= 2.0, theme);
        QVERIFY2(Colors::contrast(c.active, c.background) >= 3.0, theme);
        // the text stays legible over every part
        QVERIFY2(Colors::contrast(piecebar::textOverActive(c), c.active) >= 4.5, theme);
        QVERIFY2(Colors::contrast(c.bar, c.background) >= 4.5, theme);
    }
    s.setValue(QString(keys::ui::ColorTheme), QStringLiteral("dark"));
    QTRY_COMPARE(Colors::instance()->theme(), ColorTheme::Dark);
    // the user's own colour for the parts arriving now (Settings, Appearance, Transfers Window)
    s.setValue(QString(keys::colors::ProgressActive), QStringLiteral("#ffa040"));
    QTRY_COMPARE(piecebar::themeColors().active, QColor(QStringLiteral("#ffa040")));
    Colors::instance()->attach(nullptr);
}

void TstPieceBar::paintsInsideCellAtEveryScale()
{
    for (double scale : {1.0, 1.25, 1.5, 2.0, 2.5, 3.0}) {
        setUiScale(scale);
        QStandardItemModel model(3, 3);
        QByteArray map = cells(512, 0), fill = cells(512, 0);
        for (int i = 0; i < 128; ++i) map[i] = 2;          // the first quarter there
        map[60] = 1;                                         // one cell arriving (left of the text)
        for (int i = 400; i < 512; i += 2) fill[i] = char(100);   // partly there at the end
        model.setData(model.index(0, 1), 38, ProgressRole);
        model.setData(model.index(0, 1), QStringLiteral("38%"), Qt::DisplayRole);
        model.setData(model.index(0, 1), map, PieceMapRole);
        model.setData(model.index(0, 1), fill, PieceFillRole);
        model.setData(model.index(1, 1), 50, ProgressRole);   // no map: the incremental fallback
        model.setData(model.index(1, 1), QStringLiteral("50%"), Qt::DisplayRole);
        MxListView view;
        view.setModel(&model);
        view.resize(S(500), S(140));
        view.header()->resizeSection(0, S(100));
        view.header()->resizeSection(1, S(250));
        view.header()->resizeSection(2, S(100));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        if (view.width() < S(500))   // [mac-1] a real screen smaller than the window (a 1024-px CI display at 300 %)
            QSKIP(qPrintable(QStringLiteral("the screen cannot hold the %1-px window of scale %2").arg(S(500)).arg(scale)));
        const piecebar::Colors c = piecebar::themeColors();
        for (int round = 0; round < 2; ++round) {
            if (round == 1) {   // the bar follows the column
                view.header()->resizeSection(1, S(170));
                QCoreApplication::processEvents();
            }
            const QRect cell = view.visualRect(model.index(0, 1));
            const QImage img = view.viewport()->grab().toImage();
            const piecebar::Geometry g = piecebar::geometry(cell);
            const QString at = QStringLiteral("scale %1 round %2").arg(scale).arg(round);
            QVERIFY2(cell.contains(g.frame) && cell.contains(g.block), qPrintable(at));
            QCOMPARE(g.block.left(), cell.left());
            QCOMPARE(g.frame.right(), cell.right() - S(2));     // to the cell's normal right margin
            QCOMPARE(g.frame.top(), cell.top() + S(2));
            QCOMPARE(g.frame.bottom(), cell.bottom());
            // the outline row: bar colour from the block's left to the frame's right, nothing outside the cell
            const int yTop = g.frame.top();
            const auto top = spanOf(img, yTop, c.bar);
            QVERIFY2(top.first == cell.left() && top.second == g.frame.right(), qPrintable(at + QStringLiteral(" %1..%2").arg(top.first).arg(top.second)));
            // a row through the middle of the bar: the arriving cell is drawn, inside the frame
            const int yMid = g.map.top() + 1;   // [bar-1] the columns lie above the progress line
            const auto act = spanOf(img, yMid, c.active);
            QVERIFY2(act.first > g.inner.left() && act.second < g.inner.right(),
                     qPrintable(at + QStringLiteral(" active %1..%2 inner %3..%4 cell %5..%6 img %7")
                                         .arg(act.first).arg(act.second).arg(g.inner.left()).arg(g.inner.right())
                                         .arg(cell.left()).arg(cell.right()).arg(img.width())));
            const int expect = g.inner.left() + int(qint64(60) * g.inner.width() / 512);
            QVERIFY2(qAbs(act.first - expect) <= 1, qPrintable(at + QStringLiteral(" active at %1, want %2").arg(act.first).arg(expect)));
            // the first quarter is there (bar colour right after the outline), the end partly there, in the
            // tone of its share [bar-1]
            QCOMPARE(QColor(img.pixel(g.map.left() + 1, g.map.bottom())), c.bar);
            const QVector<Column> cols = piecebar::columns(map, fill, g.map.width());
            QCOMPARE(QColor(img.pixel(g.map.right() - 1, g.map.bottom())), piecebar::partialColor(c, cols.at(cols.size() - 2).share));
            // [bar-1] the progress line under it: 38 % of the line in the bar colour, the rest background
            const int lw = piecebar::lineWidth(38, g.line.width());
            QVERIFY(lw > 0);
            QCOMPARE(QColor(img.pixel(g.line.left() + lw - 1, g.line.bottom())), c.bar);
            QCOMPARE(QColor(img.pixel(g.line.left() + lw, g.line.bottom())), c.background);
            QCOMPARE(QColor(img.pixel(g.line.right(), g.line.top())), c.background);
            // the fallback row fills from the left by the percentage
            const QRect cell2 = view.visualRect(model.index(1, 1));
            const piecebar::Geometry g2 = piecebar::geometry(cell2);
            QCOMPARE(QColor(img.pixel(g2.inner.left() + 1, g2.inner.bottom())), c.bar);
            QCOMPARE(QColor(img.pixel(g2.inner.right() - 1, g2.inner.bottom())), c.background);
            const int mid = g2.inner.left() + g2.inner.width() / 2;
            QCOMPARE(QColor(img.pixel(mid - 2, g2.inner.bottom())), c.bar);
            QCOMPARE(QColor(img.pixel(mid + 2, g2.inner.bottom())), c.background);
            // nothing of the bar leaks into the next column
            const QRect next = view.visualRect(model.index(0, 2));
            for (int x = next.left(); x <= next.right(); ++x)
                QVERIFY2(QColor(img.pixel(x, yTop)) != c.bar, qPrintable(at));
        }
    }
    setUiScale(1.0);
}

void TstPieceBar::tipLine()
{
    QByteArray st = cells(20, 0);
    st[2] = st[3] = 1;   // one run
    st[7] = 1;
    st[10] = st[11] = st[12] = 1;
    st[19] = 1;
    QCOMPARE(piecebar::activeRuns(st), 4);
    QCOMPARE(piecebar::activeRuns(cells(5, 2)), 0);
    QCOMPARE(piecebar::tipLine(432013312LL, 1170378588LL, st), QStringLiteral("412 MB of 1.09 GB (36 %), 4 parts downloading"));
    st.fill(0);
    st[5] = 1;
    QCOMPARE(piecebar::tipLine(0, 1000, st), fmt::size(0) + QStringLiteral(" of ") + fmt::size(1000) + QStringLiteral(" (0 %), 1 part downloading"));
    QCOMPARE(piecebar::tipLine(500, 1000, QByteArray()), fmt::size(500) + QStringLiteral(" of ") + fmt::size(1000) + QStringLiteral(" (50 %)"));
}

void TstPieceBar::modelRoles()
{
    TransferModel m(nullptr, false);
    QByteArray map = cells(8, 0);
    map[0] = 2;
    map[3] = 1;
    QByteArray fill = cells(8, 0);
    fill[0] = char(255);
    TransferInfo run = dl(QStringLiteral("run"), TransferState::Transferring, QString(), 400, 1000);
    run.pieceMap = map;
    run.pieceFill = fill;
    TransferInfo paused = dl(QStringLiteral("paused"), TransferState::Paused, QStringLiteral("Paused"), 400, 1000);
    paused.pieceMap = cells(8, 0);
    paused.pieceMap[0] = 2;
    TransferInfo fresh = dl(QStringLiteral("fresh"), TransferState::FindingSources, QStringLiteral("Finding sources..."), 0, 1000);
    fresh.pieceMap = cells(8, 0);
    TransferInfo err = dl(QStringLiteral("err"), TransferState::Error, QStringLiteral("Disk full"), 400, 1000);
    err.pieceMap = map;
    TransferInfo done = dl(QStringLiteral("done"), TransferState::Completed, QStringLiteral("Complete"), 1000, 1000);
    TransferInfo queued = dl(QStringLiteral("queued"), TransferState::Queued, QStringLiteral("Locally Queued"), 300, 1000);
    for (const TransferInfo &t : {run, paused, fresh, err, done, queued}) m.addTransfer(t);
    auto at = [&](int row, int role) { return m.index(row, DStatus).data(role); };
    // transferring: the map, the percentage in the classic colours
    QCOMPARE(at(0, ProgressRole).toInt(), 40);
    QCOMPARE(at(0, PieceMapRole).toByteArray(), map);
    QCOMPARE(at(0, PieceFillRole).toByteArray(), fill);
    QVERIFY(!at(0, BarTextColorRole).isValid());
    QCOMPARE(at(0, Qt::DisplayRole).toString(), QStringLiteral("40%"));
    QVERIFY(at(0, Qt::ToolTipRole).toString().startsWith(fmt::size(400) + QStringLiteral(" of ") + fmt::size(1000) + QStringLiteral(" (40 %), 1 part downloading")));
    // paused / queued with something: the bar keeps the map, the status text inside in its colour
    QVERIFY(at(1, ProgressRole).isValid());
    QCOMPARE(at(1, PieceMapRole).toByteArray(), paused.pieceMap);
    QCOMPARE(at(1, Qt::DisplayRole).toString(), QStringLiteral("Paused"));
    QCOMPARE(at(1, BarTextColorRole).value<QColor>(), at(1, Qt::ForegroundRole).value<QColor>());
    QVERIFY(at(1, Qt::ToolTipRole).toString().contains(QStringLiteral("(40 %)")));
    QVERIFY(at(5, ProgressRole).isValid());
    QCOMPARE(at(5, Qt::DisplayRole).toString(), QStringLiteral("Locally Queued"));
    // nothing yet, an error, a finished file: the text as before, no bar
    for (int row : {2, 3, 4}) {
        QVERIFY2(!at(row, ProgressRole).isValid(), qPrintable(QString::number(row)));
        QVERIFY(!at(row, PieceMapRole).isValid());
    }
    QVERIFY(at(3, OverflowRole).toBool());   // the red text still runs on over the empty cells
    // a running download without a map (size unknown, magnet without metadata): incremental bar
    TransferInfo nomap = dl(QStringLiteral("nomap"), TransferState::Transferring, QString(), 250, 1000);
    m.addTransfer(nomap);
    QCOMPARE(m.index(6, DStatus).data(ProgressRole).toInt(), 25);
    QVERIFY(m.index(6, DStatus).data(PieceMapRole).toByteArray().isEmpty());
    // uploads: incremental only
    TransferModel u(nullptr, true);
    TransferInfo up = dl(QStringLiteral("up"), TransferState::Transferring, QString(), 300, 1000);
    up.isUpload = true;
    up.pieceMap = map;
    u.addTransfer(up);
    QCOMPARE(u.index(0, UStatus).data(ProgressRole).toInt(), 30);
    QVERIFY(!u.index(0, UStatus).data(PieceMapRole).isValid());
}

// [bar-1] the colour sets the bar is checked with: both themes and some of a user's own (Settings, Appearance)
QVector<piecebar::Colors> colourSets()
{
    auto set = [](const char *bar, const char *bg, const char *active, const char *text = nullptr) {
        piecebar::Colors c;
        c.bar = QColor(QString::fromLatin1(bar));
        c.background = QColor(QString::fromLatin1(bg));
        c.active = QColor(QString::fromLatin1(active));
        c.text = text ? QColor(QString::fromLatin1(text)) : c.bar;
        return c;
    };
    return {set("#0080ff", "#000000", "#00ff00"),                 // dark theme
            set("#0050b0", "#ffffff", "#2ea02e"),                 // light theme
            set("#0080ff", "#000000", "#00ff00", "#ff4040"),      // a status text in its own colour (dark)
            set("#0050b0", "#ffffff", "#2ea02e", "#a00000"),      // the same (light)
            set("#ff8000", "#202020", "#40ff40"),                 // user colours: orange on dark grey
            set("#00c0c0", "#ffffe0", "#c000c0"),                 // cyan on cream
            set("#808080", "#000000", "#ffff00"),                 // grey on black
            set("#ffffff", "#000080", "#ff0000")};                // white on navy
}

double deltaE(const QColor &a, const QColor &b)
{
    auto lab = [](const QColor &c) {
        auto lin = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
        const double R = lin(c.redF()), G = lin(c.greenF()), B = lin(c.blueF());
        const double X = (0.4124 * R + 0.3576 * G + 0.1805 * B) / 0.95047, Y = 0.2126 * R + 0.7152 * G + 0.0722 * B,
                     Z = (0.0193 * R + 0.1192 * G + 0.9505 * B) / 1.08883;
        auto f = [](double t) { return t > 216.0 / 24389.0 ? std::cbrt(t) : (24389.0 / 27.0 * t + 16.0) / 116.0; };
        return std::array<double, 3>{116.0 * f(Y) - 16.0, 500.0 * (f(X) - f(Y)), 200.0 * (f(Y) - f(Z))};
    };
    const auto p = lab(a), q = lab(b);
    return std::sqrt((p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]));
}

void TstPieceBar::tonesStepByStep()
{
    // shares to levels: 0 none, every share 1 ... 254 one of kTones levels, monotonic, 255 all
    QCOMPARE(piecebar::toneLevel(0), 0);
    QCOMPARE(piecebar::toneLevel(1), 1);
    QCOMPARE(piecebar::toneLevel(254), piecebar::kTones);
    QCOMPARE(piecebar::toneLevel(255), piecebar::kTones + 1);
    for (int s = 2; s <= 255; ++s) QVERIFY(piecebar::toneLevel(s) >= piecebar::toneLevel(s - 1));
    // 20, 40, 60 and 80 % of a column are four different tones
    QSet<int> seen;
    for (int pct : {20, 40, 60, 80}) seen.insert(piecebar::toneLevel(pct * 255 / 100));
    QCOMPARE(seen.size(), 4);
    for (const piecebar::Colors &c : colourSets()) {
        const QString at = c.bar.name() + QLatin1Char('/') + c.background.name();
        const QVector<QColor> t = piecebar::tones(c);
        QCOMPARE(t.size(), piecebar::kTones);
        const double total = deltaE(c.background, c.bar);
        double prev = 0;
        for (int i = 0; i < t.size(); ++i) {
            // never the background or the bar colour, further from the background with every step
            QVERIFY2(t[i] != c.background && t[i] != c.bar, qPrintable(at));
            const double d = deltaE(c.background, t[i]);
            QVERIFY2(d > prev, qPrintable(at + QStringLiteral(" tone %1").arg(i)));
            prev = d;
            // steps a person tells apart: about an eighth of the way each (CIELAB), never under 5
            const double step = deltaE(i == 0 ? c.background : t[i - 1], t[i]);
            QVERIFY2(step >= qMin(5.0, total / 16), qPrintable(at + QStringLiteral(" step %1: %2 of %3").arg(i).arg(step).arg(total)));
            // green (arriving now) stays apart from every tone
            QVERIFY2(deltaE(c.active, t[i]) >= 20, qPrintable(at + QStringLiteral(" active vs tone %1").arg(i)));
        }
        QVERIFY2(deltaE(t.last(), c.bar) >= qMin(5.0, total / 16), qPrintable(at));
        // partialColor of a share is the tone of its level
        QCOMPARE(piecebar::partialColor(c, 1), t.first());
        QCOMPARE(piecebar::partialColor(c, 254), t.last());
    }
}

void TstPieceBar::textLegibleOverEveryPart()
{
    // by calculation, for every set of parts that can lie under the text (missing, the tones, verified: 2^9):
    // the two pens of the bar against every part they lie on. Both themes: at least 4.5:1 everywhere. The user's
    // own colours: at least what the classic parts give (textFloor) or 3:1, the lower
    const int kinds = piecebar::kTones + 2;
    const QVector<piecebar::Colors> sets = colourSets();
    for (int n = 0; n < sets.size(); ++n) {
        const piecebar::Colors &c = sets[n];
        const QString at = c.bar.name() + QLatin1Char('/') + c.background.name() + QLatin1Char('/') + c.text.name();
        const double want = n < 4 ? 4.5 : qMin(piecebar::textFloor(c), 3.0);
        double worst = 99;
        for (quint32 mask = 1; mask < (1u << kinds); ++mask) {
            const piecebar::TextPens tp = piecebar::textPens(c, mask);
            for (int k = 0; k < kinds; ++k) {
                if (!(mask & (1u << k)))
                    continue;
                const double got = Colors::contrast(k <= tp.split ? tp.low : tp.high, piecebar::partColor(c, k));
                worst = qMin(worst, got);
                QVERIFY2(got >= want - 1e-9, qPrintable(at + QStringLiteral(" parts %1, kind %2: %3:1").arg(mask, 0, 2).arg(k).arg(got)));
            }
        }
        // the classic look stays where it reads: missing and verified only (a bar filled in order)
        const piecebar::TextPens classic = piecebar::textPens(c, 1u | (1u << (kinds - 1)));
        if (n < 4) {
            QCOMPARE(classic.low, c.text);
            QCOMPARE(classic.high, c.background);
        }
        const piecebar::TextPens all = piecebar::textPens(c, (1u << kinds) - 1);
        qInfo("%s: worst %.2f:1 over all sets of parts; every part: %s up to tone %d, %s above", qPrintable(at), worst,
              qPrintable(all.low.name()), all.split, qPrintable(all.high.name()));
        const double act = Colors::contrast(piecebar::textOverActive(c), c.active);
        QVERIFY2(act >= 4.5 || act >= qMax(Colors::contrast(QColor(Qt::black), c.active), Colors::contrast(QColor(Qt::white), c.active)) - 1e-9, qPrintable(at));
    }
}

void TstPieceBar::lineWidths()
{
    QCOMPARE(piecebar::lineWidth(-1, 200), -1);    // no line asked
    QCOMPARE(piecebar::lineWidth(100, 200), -1);   // complete: no line
    QCOMPARE(piecebar::lineWidth(0, 200), 0);      // a line with nothing in it
    QCOMPARE(piecebar::lineWidth(1, 200), 2);
    QCOMPARE(piecebar::lineWidth(1, 50), 1);       // at least one pixel above 0 %
    QCOMPARE(piecebar::lineWidth(41, 200), 82);
    QCOMPARE(piecebar::lineWidth(99, 200), 198);
    QCOMPARE(piecebar::lineWidth(99, 60), 59);     // never the whole width below 100 %
    QCOMPARE(piecebar::lineWidth(41, 1), -1);      // no room
}

void TstPieceBar::lineOnlyWithAMap()
{
    // the list draws the line for a download with a map (a file, a bundle), not for one without (an upload,
    // a download whose map is not known) nor at 100 %
    QByteArray map = cells(64, 0);
    for (int i = 0; i < 64; i += 3) map[i] = 2;   // sparse, about a third
    TransferModel m(nullptr, false);
    TransferInfo file = dl(QStringLiteral("file"), TransferState::Transferring, QString(), 41, 100);
    file.pieceMap = map;
    TransferInfo bundle = dl(QStringLiteral("bundle"), TransferState::Transferring, QString(), 41, 100);
    bundle.isBundle = true;
    bundle.pieceMap = map;
    TransferInfo nomap = dl(QStringLiteral("nomap"), TransferState::Transferring, QString(), 41, 100);
    TransferInfo full = dl(QStringLiteral("full"), TransferState::Transferring, QString(), 999, 1000);   // 99 %
    full.pieceMap = cells(64, 2);
    full.pieceMap[63] = 1;
    for (const TransferInfo &t : {file, bundle, nomap, full}) m.addTransfer(t);
    TransferModel um(nullptr, true);
    TransferInfo up = dl(QStringLiteral("up"), TransferState::Transferring, QString(), 41, 100);
    up.isUpload = true;
    up.pieceMap = map;
    um.addTransfer(up);
    const piecebar::Colors c = piecebar::themeColors();
    auto lineOf = [&](TransferModel &model, int row, int col) {
        MxListView view;
        view.setModel(&model);
        view.resize(S(700), S(200));
        for (int i = 0; i < model.columnCount(); ++i) view.header()->resizeSection(i, i == col ? S(250) : S(40));
        view.show();
        if (!QTest::qWaitForWindowExposed(&view))
            return -2;
        QCoreApplication::processEvents();
        const QRect cell = view.visualRect(model.index(row, col));
        const QImage img = view.viewport()->grab().toImage();
        const piecebar::Geometry g = piecebar::geometry(cell);
        // the line: background pixels in the line's bottom row after the bar colour from its left edge
        int n = 0;
        while (n < g.line.width() && QColor(img.pixel(g.line.left() + n, g.line.bottom())) == c.bar) ++n;
        bool restBackground = true;
        for (int x = g.line.left() + n; x <= g.line.right(); ++x)
            restBackground &= QColor(img.pixel(x, g.line.bottom())) == c.background;
        // and the gap row above it is background at both ends (the centred text may cross it): that is the
        // line, not columns that fill the bar from the left
        const bool gap = QColor(img.pixel(g.line.left() + 1, g.line.top() - 1)) == c.background
                         && QColor(img.pixel(g.line.right() - 1, g.line.top() - 1)) == c.background;
        return gap && restBackground ? n : -1;
    };
    const int fileLine = lineOf(m, 0, DStatus);
    QVERIFY2(fileLine > 0, qPrintable(QString::number(fileLine)));
    QCOMPARE(lineOf(m, 1, DStatus), fileLine);   // a bundle: the same
    QCOMPARE(lineOf(m, 2, DStatus), -1);         // no map: the classic bar, no line
    QVERIFY(lineOf(m, 3, DStatus) > 0);          // 99 %: still a line, one pixel short
    QCOMPARE(lineOf(um, 0, UStatus), -1);        // an upload: no map, no line
    // the tool tip explains the bar where it has a line
    QVERIFY(m.index(0, DStatus).data(Qt::ToolTipRole).toString().contains(piecebar::legendLine()));
    QVERIFY(m.index(1, DStatus).data(Qt::ToolTipRole).toString().contains(piecebar::legendLine()));
    QVERIFY(!m.index(2, DStatus).data(Qt::ToolTipRole).toString().contains(piecebar::legendLine()));
}

void TstPieceBar::lineClearOfThePercentage()
{
    // where the centred percentage lies against the line along the bottom (measured: along the top the digits
    // reach into it at every scale): clear of it at 125 and 150 %; at 100 % the inner part is 10 px and the
    // digits 8, so their last row lies on the line's first, in the colour that reads there
    for (double scale : {1.0, 1.25, 1.5}) {
        setUiScale(scale);
        MxListView view;
        QStandardItemModel model(1, 1);
        view.setModel(&model);
        const QRect cell(0, 0, S(230), view.sizeHintForRow(0));
        const piecebar::Geometry g = piecebar::geometry(cell);
        QVERIFY(!g.line.isEmpty());
        const piecebar::Colors c = piecebar::themeColors();
        for (const QString &t : {QStringLiteral("41%"), QStringLiteral("100%")}) {
            QImage img(cell.size(), QImage::Format_RGB32);
            img.fill(c.background);
            QPainter p(&img);
            p.setFont(view.font());
            piecebar::paint(&p, cell, piecebar::columns(QByteArray(10, 0), QByteArray(), g.map.width()), t, c, 0);
            p.end();
            int overlap = 0;   // rows of the line with ink of the text
            for (int y = g.line.top(); y <= g.line.bottom(); ++y)
                for (int x = g.line.left(); x <= g.line.right(); ++x)
                    if (QColor(img.pixel(x, y)) != c.background) { ++overlap; break; }
#ifdef Q_OS_MACOS
            const int may = 1;   // the Mac's font: the digits are a row taller at 125 % too
#else
            const int may = scale == 1.0 ? 1 : 0;
#endif
            QVERIFY2(overlap <= may, qPrintable(QStringLiteral("%1 at %2: %3 rows").arg(t).arg(scale).arg(overlap)));
        }
    }
    setUiScale(1.0);
}

// [bar-1] the cost of painting: the Transfers list repaints every second, with hundreds of rows. 400 cells of a
// sparse torrent (2,000 cells, random), each with its colours, geometry, columns and paint, as the list does.
// Prints the time; fails only far above what a list can take (a whole second for 400 rows).
void TstPieceBar::paintCost()
{
    for (double scale : {1.0, 1.5}) {
        setUiScale(scale);
        QImage img(S(260), S(17), QImage::Format_ARGB32_Premultiplied);
        QFont f = QApplication::font();
        QRandomGenerator rng(41);
        QVector<QByteArray> maps, fills;
        for (int k = 0; k < 16; ++k) {
            QByteArray st(2000, 0), fi(2000, 0);
            for (int i = 0; i < st.size(); ++i) {
                const quint32 r = rng.bounded(100);
                st[i] = r < 41 ? 2 : r < 43 ? 1 : 0;
                if (st[i] == 0 && rng.bounded(4) == 0) fi[i] = char(rng.bounded(1, 255));
            }
            maps << st;
            fills << fi;
        }
        const QRect cell(0, 0, img.width(), img.height());
        auto once = [&] {
            QPainter p(&img);
            p.setFont(f);
            for (int row = 0; row < 400; ++row) {
                const piecebar::Colors c = piecebar::themeColors();
                const piecebar::Geometry g = piecebar::geometry(cell);
                const QVector<Column> cols = piecebar::columns(maps[row % 16], fills[row % 16], g.inner.width());
                piecebar::paint(&p, cell, cols, QStringLiteral("41%"), c, 41);
            }
        };
        once();   // warm up
        QElapsedTimer t;
        t.start();
        const int rounds = 10;
        for (int i = 0; i < rounds; ++i) once();
        const double ms = double(t.nsecsElapsed()) / 1e6 / rounds;
        qInfo("paint cost at %.0f %%: %.2f ms for 400 cells", scale * 100, ms);
        QVERIFY2(ms < 1000.0, qPrintable(QString::number(ms)));
    }
    setUiScale(1.0);
}

// [bar-1] pictures for a person, only with MX_BAR_PICTURES=<folder> (MX_BAR_TAG=before|after): the Transfers
// bar of invented downloads, sparse at 10, 41 and 80 %, sequential at 41 %, paused at 41 %, dark and light, 100
// and 150 %. With the tag "after" and a "before" picture in the folder, both go into one picture, one above the other.
void TstPieceBar::pictures()
{
    const QString dir = qEnvironmentVariable("MX_BAR_PICTURES");
    if (dir.isEmpty())
        QSKIP("MX_BAR_PICTURES not set");
    const QString tag = qEnvironmentVariable("MX_BAR_TAG", QStringLiteral("after"));
    QDir().mkpath(dir);
    SimpleSettings s;
    Colors::instance()->attach(&s);
    auto sparse = [](int pct, quint32 seed) {
        QRandomGenerator rng(seed);
        QByteArray st(1200, 0), fi(1200, 0);
        for (int i = 0; i < st.size(); ++i) {
            const quint32 r = rng.bounded(1000);
            if (r < quint32(pct * 10)) st[i] = 2;
            else if (r < quint32(pct * 10) + 8) st[i] = 1;
            else if (rng.bounded(5) == 0) fi[i] = char(rng.bounded(1, 255));
        }
        return qMakePair(st, fi);
    };
    struct Row { QString name, text; int pct; QByteArray st, fi; };
    QVector<Row> rows;
    for (int pct : {10, 41, 80}) {
        const auto m = sparse(pct, quint32(pct));
        rows.append({QStringLiteral("Sample Show S01 (sparse, %1 %)").arg(pct), QStringLiteral("%1%").arg(pct), pct, m.first, m.second});
    }
    {
        QByteArray st(1200, 0), fi(1200, 0);
        for (int i = 0; i < 492; ++i) st[i] = 2;
        for (int i = 492; i < 500; ++i) st[i] = 1;
        fi[500] = char(90);
        rows.append({QStringLiteral("example-os-26.04.iso (in order, 41 %)"), QStringLiteral("41%"), 41, st, fi});
    }
    {
        auto m = sparse(41, 7);
        for (char &c : m.first) if (c == 1) c = 0;
        rows.append({QStringLiteral("Fixture Podcast Pack (paused, 41 %)"), QStringLiteral("Paused"), 41, m.first, m.second});
    }
    for (const char *theme : {"dark", "light"}) {
        s.setValue(QString(keys::ui::ColorTheme), QString::fromLatin1(theme));
        QTRY_COMPARE(Colors::instance()->theme(), QByteArray(theme) == "dark" ? ColorTheme::Dark : ColorTheme::Light);
        for (double scale : {1.0, 1.5}) {
            setUiScale(scale);
            QStandardItemModel model(rows.size(), 2);
            model.setHorizontalHeaderLabels({QStringLiteral("File"), QStringLiteral("Status")});
            for (int i = 0; i < rows.size(); ++i) {
                model.setData(model.index(i, 0), rows[i].name, Qt::DisplayRole);
                model.setData(model.index(i, 1), rows[i].pct, ProgressRole);
                model.setData(model.index(i, 1), rows[i].text, Qt::DisplayRole);
                model.setData(model.index(i, 1), rows[i].st, PieceMapRole);
                model.setData(model.index(i, 1), rows[i].fi, PieceFillRole);
            }
            MxListView view;
            view.setModel(&model);
            view.header()->resizeSection(0, S(250));
            view.header()->resizeSection(1, S(230));
            view.resize(S(500), view.header()->height() + view.sizeHintForRow(0) * rows.size() + S(6));
            view.show();
            QVERIFY(QTest::qWaitForWindowExposed(&view));
            QCoreApplication::processEvents();
            const QImage img = view.grab().toImage();
            const QString base = QStringLiteral("%1/bar-%2-%3").arg(dir, QString::fromLatin1(theme)).arg(int(scale * 100));
            QVERIFY(img.save(base + QLatin1Char('-') + tag + QStringLiteral(".png")));
            const QImage before(base + QStringLiteral("-before.png"));
            if (tag == QLatin1String("after") && !before.isNull()) {
                const int gap = S(18);
                QImage both(qMax(before.width(), img.width()), before.height() + img.height() + 2 * gap, QImage::Format_RGB32);
                both.fill(QColor(0xc0, 0xc0, 0xc0));
                QPainter p(&both);
                p.setPen(Qt::black);
                p.drawText(QRect(S(4), 0, both.width(), gap), Qt::AlignVCenter, QStringLiteral("before (6.02)"));
                p.drawImage(0, gap, before);
                p.drawText(QRect(S(4), gap + before.height(), both.width(), gap), Qt::AlignVCenter, QStringLiteral("after (bar-1)"));
                p.drawImage(0, 2 * gap + before.height(), img);
                p.end();
                QVERIFY(both.save(base + QStringLiteral("-before-after.png")));
            }
        }
    }
    setUiScale(1.0);
    s.setValue(QString(keys::ui::ColorTheme), QStringLiteral("dark"));
    QTRY_COMPARE(Colors::instance()->theme(), ColorTheme::Dark);
    Colors::instance()->attach(nullptr);
}

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    fmt::setGroupSeparator(QLatin1Char(' '));
    TstPieceBar t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_piece_bar.moc"

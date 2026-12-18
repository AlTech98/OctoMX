// SPDX-License-Identifier: GPL-3.0-or-later
// [ui-i] The download bar as a map of the file: cells to pixel columns (edge cases), the incremental
// fallback, the colours of both themes, the bar painted inside its cell over the whole column at every
// interface scale (and following the column when it is resized), the tool tip line and the roles the
// Transfers model gives.
#include <algorithm>

#include <QtCore/QElapsedTimer>
#include <QtCore/QSet>
#include <QtCore/QTemporaryDir>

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
#include "ui/kit/theme_file.h"
#include "ui/kit/theme_manager.h"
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
    void percentThree();
    void tonesStepByStep();
    void textLegibleOverEveryPart();
    void textOneColourWithOutline();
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
        // the text stays legible over every part: [next-small] one colour with an outline it reads on
        // [next-small] the percentage in the list's text colour, read on its outline
        QCOMPARE(c.text, color(keys::colors::ListText));
        const piecebar::TextInk ink = piecebar::textInk(c);
        QVERIFY2(Colors::contrast(ink.fill, ink.outline) >= 4.5, theme);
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
        // no map: the incremental fallback. [next-small] at 30 %, so that its edge lies clear of the centred text, whose
        // outline covers the whole height of the bar at 100 %
        model.setData(model.index(1, 1), 30, ProgressRole);
        model.setData(model.index(1, 1), QStringLiteral("30%"), Qt::DisplayRole);
        MxListView view;
        view.setModel(&model);
        view.resize(S(500), S(140));
        // [small-612] the list's own default widths: widths set by hand before the list is shown are replaced by
        // the list's fitting (at 300 % the bar's column was 142 px, and the 30 % edge lay under the text)
        view.setDefaultColumnWidths({100, 250, 100});
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        if (view.width() < S(500)) {
            const QString why = QStringLiteral("the screen cannot hold the %1-px window of scale %2").arg(S(500)).arg(scale);
            // [small-612] ctest gives this test a screen large enough for every scale (tests/ui/CMakeLists.txt):
            // there a small screen is a fault, not a reason to test less
            if (QGuiApplication::platformName() == QLatin1String("offscreen"))
                QFAIL(qPrintable(why + QStringLiteral(" (run it with QT_QPA_PLATFORM=offscreen:configfile=piece_bar_screen.json in the build's tests/ui)")));
            QSKIP(qPrintable(why));   // [mac-1] a real screen smaller than the window (a 1024-px CI display at 300 %)
        }
        QCOMPARE(view.header()->sectionSize(1), S(250));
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
            const int edge = g2.inner.left() + (g2.inner.width() * 30 + 50) / 100;   // the first column not filled
            QCOMPARE(QColor(img.pixel(edge - 2, g2.inner.bottom())), c.bar);
            QCOMPARE(QColor(img.pixel(edge - 1, g2.inner.top())), c.bar);
            QCOMPARE(QColor(img.pixel(edge, g2.inner.top())), c.background);
            QCOMPARE(QColor(img.pixel(edge + 2, g2.inner.bottom())), c.background);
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

// [next-small] the colours of the built-in themes the bar is drawn with: its own three and every text colour it can
// carry (the percentage in the list's text colour, A, or in the bar colour, B; a status in its own colour)
struct ThemeBar {
    QString id;
    piecebar::Colors c;
    QList<QPair<QString, QColor>> texts;
};
QVector<ThemeBar> builtinThemeBars()
{
    static QTemporaryDir profile;
    themes::Manager::instance()->setProfileDir(profile.filePath(QStringLiteral("profile")));
    QVector<ThemeBar> out;
    for (const QString &id : {QStringLiteral("classic"), QStringLiteral("classic-light"), QStringLiteral("modern-dark"), QStringLiteral("modern-light")}) {
        QString why;
        const themes::ThemePtr t = themes::Manager::instance()->load(id, &why);
        if (!t)
            qFatal("theme %s: %s", qPrintable(id), qPrintable(why));
        ThemeBar b;
        b.id = id;
        b.c.bar = t->color(QString(keys::colors::ProgressBar));
        b.c.background = t->color(QString(keys::colors::ProgressBackground));
        b.c.active = t->color(QString(keys::colors::ProgressActive));
        b.c.text = b.c.bar;
        b.texts.append({QStringLiteral("percentage A (list text)"), t->color(QString(keys::colors::ListText))});
        b.texts.append({QStringLiteral("percentage B (bar)"), b.c.bar});
        for (const QString &k : {QString(keys::colors::TransferActive), QString(keys::colors::TransferQueued), QString(keys::colors::TransferComplete),
                                 QString(keys::colors::TransferError), QString(keys::colors::TransferPaused), QString(ckeys::TransferWaiting),
                                 QString(ckeys::TransferNegotiating), QString(ckeys::TransferCancelled), QString(ckeys::TransferRemoteQueued),
                                 QString(ckeys::TransferBusy)})
            b.texts.append({k, t->color(k)});
        out << b;
    }
    return out;
}

void TstPieceBar::textLegibleOverEveryPart()
{
    // [next-small] the text is one colour with an outline whatever lies under it (textOneColourWithOutline shows it
    // pixel by pixel): it reads wherever its fill reads on its outline. For every colour set, the user's own too, and
    // every text colour of the built-in themes: at least 4.5:1 (before: two pens chosen for the parts under the
    // text, 4.5:1 in the themes, only what the classic parts gave or 3:1 in the user's colours)
    const QVector<piecebar::Colors> sets = colourSets();
    for (int n = 0; n < sets.size(); ++n) {
        const piecebar::Colors &c = sets[n];
        const QString at = c.bar.name() + QLatin1Char('/') + c.background.name() + QLatin1Char('/') + c.text.name();
        const piecebar::TextInk ink = piecebar::textInk(c);
        QCOMPARE(ink.fill, c.text);
        const double got = Colors::contrast(ink.fill, ink.outline);
        QVERIFY2(got >= 4.5, qPrintable(at + QStringLiteral(": %1:1").arg(got)));
        // the classic look stays on a plain empty bar: the outline is the background there, so it cannot be seen
        if (n < 4)
            QCOMPARE(ink.outline, c.background);
        qInfo("%s: the text %s outlined in %s, %.2f:1", qPrintable(at), qPrintable(ink.fill.name()), qPrintable(ink.outline.name()), got);
    }
    for (const ThemeBar &b : builtinThemeBars()) {
        for (const auto &t : b.texts) {
            piecebar::Colors c = b.c;
            c.text = t.second;
            const piecebar::TextInk ink = piecebar::textInk(c);
            const double got = Colors::contrast(ink.fill, ink.outline);
            const QString at = b.id + QLatin1Char(' ') + t.first;
            QVERIFY2(got >= 4.5, qPrintable(at + QStringLiteral(": %1:1").arg(got)));
            qInfo("%s: %s outlined in %s (%s), %.2f:1", qPrintable(at), qPrintable(ink.fill.name()), qPrintable(ink.outline.name()),
                  ink.outline == c.background ? "the background" : "not the background", got);
        }
        // the percentage of both classic themes, A and B: the outline is the background, not seen on an empty bar
        if (b.id.startsWith(QLatin1String("classic")))
            for (int i : {0, 1}) {
                piecebar::Colors c = b.c;
                c.text = b.texts.at(i).second;
                QCOMPARE(piecebar::textInk(c).outline, b.c.background);
            }
    }
}

// [next-small] the owner: the percentage was "impossible to read" over a bar of many narrow parts. Painted over two
// bars of stripes one pixel wide that differ in every column (every kind of part: missing, the tones, verified,
// arriving now), in every built-in theme, at 100, 125, 150 and 200 %, on a plain screen and on one with two device
// pixels per point (a Mac's Retina screen, drawn another way before), the percentage and a status text:
//   one colour: every pixel the text covers fully (the same on both bars) is the fill, the outline or a mix of the
//   two, nothing of the parts under it;
//   an outline all round: no pixel nearer the fill than the outline has a neighbour that the bar shows through;
//   the text is there, and the fill reads on the outline (at least 4.5:1).
void TstPieceBar::textOneColourWithOutline()
{
    int checked = 0;
    for (const ThemeBar &b : builtinThemeBars()) {
        for (double scale : {1.0, 1.25, 1.5, 2.0}) {
            setUiScale(scale);
            for (int dpr : {1, 2}) {
                const QColor paused = std::find_if(b.texts.cbegin(), b.texts.cend(), [](const auto &e) {
                                          return e.first == QLatin1String(keys::colors::TransferPaused);
                                      })->second;
                for (const auto &t : {qMakePair(QStringLiteral("41%"), b.texts.at(0).second), qMakePair(QStringLiteral("41%"), b.texts.at(1).second),
                                      qMakePair(QStringLiteral("Paused"), paused)}) {
                    piecebar::Colors c = b.c;
                    c.text = t.second;
                    const QRect cell(0, 0, S(230), S(17));
                    const piecebar::Geometry g = piecebar::geometry(cell);
                    const int kinds = piecebar::kTones + 3;   // missing, the tones, verified, arriving now
                    auto bar = [&](int shift) {
                        QVector<Column> cols(g.map.width());
                        for (int x = 0; x < cols.size(); ++x) {
                            const int k = (x + shift) % kinds;
                            cols[x].active = k == kinds - 1;
                            cols[x].share = k == 0 ? 0 : k >= piecebar::kTones + 1 ? 255 : 1 + (k - 1) * 254 / piecebar::kTones + 1;
                        }
                        return cols;
                    };
                    auto draw = [&](int shift, bool withText) {
                        QImage img(cell.size() * dpr, QImage::Format_RGB32);
                        img.setDevicePixelRatio(dpr);
                        img.fill(Qt::gray);
                        QPainter p(&img);
                        QFont f = QApplication::font();
                        f.setPixelSize(S(11));
                        p.setFont(f);
                        piecebar::paint(&p, cell, bar(shift), withText ? t.first : QString(), c, 41);
                        p.end();
                        return img;
                    };
                    const QImage a = draw(0, true), a0 = draw(0, false), bb = draw(kinds / 2, true), b0 = draw(kinds / 2, false);
                    const piecebar::TextInk ink = piecebar::textInk(c);
                    const QString at = QStringLiteral("%1 %2 in %5 at %3 %, dpr %4").arg(b.id, t.first).arg(scale * 100).arg(dpr).arg(t.second.name());
                    QVERIFY2(Colors::contrast(ink.fill, ink.outline) >= 4.5, qPrintable(at));
                    const int w = a.width(), h = a.height();
                    // the text as one picture laid over the bar: from the same pixel over two different parts, how much
                    // of the part still shows (1 - coverage) and the text's own colour there. -1: no part shows a
                    // difference big enough to tell
                    QVector<double> cover(w * h, 0.0);
                    QVector<QColor> own(w * h);
                    auto onLine = [&](const QColor &x, double *tt) {
                        // x = outline + (fill - outline) * t for one t in [0, 1], each channel within 8
                        const int d[3] = {ink.fill.red() - ink.outline.red(), ink.fill.green() - ink.outline.green(), ink.fill.blue() - ink.outline.blue()};
                        const int v[3] = {x.red() - ink.outline.red(), x.green() - ink.outline.green(), x.blue() - ink.outline.blue()};
                        int big = 0;
                        for (int i = 1; i < 3; ++i)
                            if (qAbs(d[i]) > qAbs(d[big])) big = i;
                        *tt = d[big] == 0 ? 0.0 : qBound(0.0, double(v[big]) / d[big], 1.0);
                        for (int i = 0; i < 3; ++i)
                            if (qAbs(v[i] - d[i] * *tt) > 8.0) return false;
                        return true;
                    };
                    for (int y = 0; y < h; ++y)
                        for (int x = 0; x < w; ++x) {
                            const QColor pa(a.pixel(x, y)), pb(bb.pixel(x, y)), qa(a0.pixel(x, y)), qb(b0.pixel(x, y));
                            double t0 = 0;
                            if (qa == qb) {
                                // the same under both (the frame, the gap above the line, the line): it counts as covered
                                // where it shows the text's colours (the outline is often the background there)
                                cover[y * w + x] = pa == pb && onLine(pa, &t0) ? 1.0 : 0.0;
                                own[y * w + x] = pa;
                                if (pa == qa && t0 > 0.0 && t0 < 1.0)
                                    cover[y * w + x] = 0.0;   // a part between the two colours, not the text
                                if (pa == qa && t0 >= 1.0)
                                    cover[y * w + x] = 0.0;   // a part in the text's own colour, not the text
                                continue;
                            }
                            if (pa == qa && pb == qb)
                                continue;
                            const int ca[3] = {pa.red(), pa.green(), pa.blue()}, cb[3] = {pb.red(), pb.green(), pb.blue()};
                            const int ua[3] = {qa.red(), qa.green(), qa.blue()}, ub[3] = {qb.red(), qb.green(), qb.blue()};
                            int k = 0;
                            for (int i = 1; i < 3; ++i)
                                if (qAbs(ua[i] - ub[i]) > qAbs(ua[k] - ub[k])) k = i;
                            if (qAbs(ua[k] - ub[k]) < 40) {
                                cover[y * w + x] = pa == pb ? 1.0 : -1.0;
                                if (pa == pb) own[y * w + x] = pa;
                                continue;
                            }
                            const double al = qBound(0.0, 1.0 - double(ca[k] - cb[k]) / double(ua[k] - ub[k]), 1.0);
                            cover[y * w + x] = al;
                            if (al > 0.0)
                                own[y * w + x] = QColor(qBound(0, int(std::lround((ca[0] - ua[0] * (1 - al)) / al)), 255),
                                                        qBound(0, int(std::lround((ca[1] - ua[1] * (1 - al)) / al)), 255),
                                                        qBound(0, int(std::lround((ca[2] - ua[2] * (1 - al)) / al)), 255));
                        }
                    int fillPixels = 0;
                    for (int y = 0; y < h; ++y)
                        for (int x = 0; x < w; ++x) {
                            const double al = cover[y * w + x];
                            if (al < 0.5)
                                continue;
                            double tt = 0;
                            QVERIFY2(onLine(own[y * w + x], &tt),
                                     qPrintable(at + QStringLiteral(": the text is %1 at (%2, %3), not its colour or its outline's").arg(own[y * w + x].name()).arg(x).arg(y)));
                            if (tt <= 0.5 || al < 0.9)
                                continue;
                            ++fillPixels;
                            for (int dy = -1; dy <= 1; ++dy)
                                for (int dx = -1; dx <= 1; ++dx) {
                                    const int xx = x + dx, yy = y + dy;
                                    if (xx < 0 || yy < 0 || xx >= w || yy >= h)
                                        continue;
                                    QVERIFY2(cover[yy * w + xx] >= 0.95,
                                             qPrintable(at + QStringLiteral(": the bar shows at (%1, %2) beside the text's colour at (%3, %4)").arg(xx).arg(yy).arg(x).arg(y)));
                                }
                        }
                    QVERIFY2(fillPixels >= 10 * dpr * dpr, qPrintable(at + QStringLiteral(": %1 pixels of text").arg(fillPixels)));
                    ++checked;
                }
            }
        }
    }
    setUiScale(1.0);
    qInfo("%d bars checked pixel by pixel", checked);
    QCOMPARE(checked, 4 * 4 * 2 * 3);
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
        // [next-small] the centred text and its outline lie over everything, the line too (at 100 % the outline
        // reaches the line's last row): the columns of its box are not read
        const int tw = QFontMetrics(view.font()).horizontalAdvance(model.index(row, col).data().toString());
        const int boxL = g.frame.center().x() - tw / 2 - S(3), boxR = g.frame.center().x() + tw / 2 + S(3);
        auto inBox = [&](int x) { return x >= boxL && x <= boxR; };
        // the line: background pixels in the line's bottom row after the bar colour from its left edge
        int n = 0;
        while (n < g.line.width() && (inBox(g.line.left() + n) || QColor(img.pixel(g.line.left() + n, g.line.bottom())) == c.bar)) ++n;
        bool restBackground = true;
        for (int x = g.line.left() + n; x <= g.line.right(); ++x)
            restBackground &= inBox(x) || QColor(img.pixel(x, g.line.bottom())) == c.background;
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
    for (double scale : {1.0, 1.5, 2.0}) {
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
        qInfo("paint cost at %.0f %%: %.2f ms for 400 cells, %.0f rows a second", scale * 100, ms, 400.0 * 1000.0 / ms);
        QVERIFY2(ms < 1000.0, qPrintable(QString::number(ms)));
    }
    setUiScale(1.0);
}

// [bar-1] pictures for a person, only with MX_BAR_PICTURES=<folder> (MX_BAR_TAG=before|after): the Transfers
// bar of invented downloads (sparse with parts arriving now at 10, 41 and 80 %, in order at 41 %, just started, paused
// at 41 %) in the themes Classic, Classic Light and Modern Dark, at 100 and 200 %. [next-small] With the tag "after"
// and every "before" picture in the folder, all of them go into one picture, before on the left and after on the
// right: <folder>/percent-before-after.png.
void TstPieceBar::pictures()
{
    const QString dir = qEnvironmentVariable("MX_BAR_PICTURES");
    if (dir.isEmpty())
        QSKIP("MX_BAR_PICTURES not set");
    const QString tag = qEnvironmentVariable("MX_BAR_TAG", QStringLiteral("after"));
    QDir().mkpath(dir);
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    themes::Manager::instance()->setProfileDir(profile.filePath(QStringLiteral("profile")));
    SimpleSettings s;
    Colors::instance()->attach(&s);
    auto sparse = [](int pct, quint32 seed) {
        QRandomGenerator rng(seed);
        QByteArray st(1200, 0), fi(1200, 0);
        for (int i = 0; i < st.size(); ++i) {
            const quint32 r = rng.bounded(1000);
            if (r < quint32(pct * 10)) st[i] = 2;
            else if (r < quint32(pct * 10) + 30) st[i] = 1;   // parts arriving now (green), every few pixels
            else if (rng.bounded(5) == 0) fi[i] = char(rng.bounded(1, 255));
        }
        return qMakePair(st, fi);
    };
    struct Row { QString name, text; int pct; QByteArray st, fi; QString status; };
    QVector<Row> rows;
    for (int pct : {10, 41, 80}) {
        const auto m = sparse(pct, quint32(pct));
        rows.append({QStringLiteral("Sample Show S01 (sparse, %1 %)").arg(pct), QStringLiteral("%1%").arg(pct), pct, m.first, m.second, {}});
    }
    {
        QByteArray st(1200, 0), fi(1200, 0);
        for (int i = 0; i < 492; ++i) st[i] = 2;
        for (int i = 492; i < 500; ++i) st[i] = 1;
        fi[500] = char(90);
        rows.append({QStringLiteral("example-os-26.04.iso (in order, 41 %)"), QStringLiteral("41%"), 41, st, fi, {}});
    }
    rows.append({QStringLiteral("Fixture Lecture 03.mkv (just started)"), QStringLiteral("0%"), 0, QByteArray(1200, 0), QByteArray(1200, 0), {}});
    {
        auto m = sparse(41, 7);
        for (char &c : m.first) if (c == 1) c = 0;
        rows.append({QStringLiteral("Fixture Podcast Pack (paused, 41 %)"), QStringLiteral("Paused"), 41, m.first, m.second,
                     QString(keys::colors::TransferPaused)});
    }
    const QStringList themeIds{QStringLiteral("classic"), QStringLiteral("classic-light"), QStringLiteral("modern-dark")};
    const QList<double> scales{1.0, 2.0};
    for (const QString &theme : themeIds) {
        QString why;
        QVERIFY2(themes::Manager::instance()->choose(theme, &why), qPrintable(why));
        for (double scale : scales) {
            setUiScale(scale);
            QStandardItemModel model(rows.size(), 2);
            model.setHorizontalHeaderLabels({QStringLiteral("File"), QStringLiteral("Status")});
            for (int i = 0; i < rows.size(); ++i) {
                model.setData(model.index(i, 0), rows[i].name, Qt::DisplayRole);
                model.setData(model.index(i, 1), rows[i].pct, ProgressRole);
                model.setData(model.index(i, 1), rows[i].text, Qt::DisplayRole);
                model.setData(model.index(i, 1), rows[i].st, PieceMapRole);
                model.setData(model.index(i, 1), rows[i].fi, PieceFillRole);
                if (!rows[i].status.isEmpty())
                    model.setData(model.index(i, 1), color(rows[i].status), BarTextColorRole);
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
            const QString base = QStringLiteral("%1/bar-%2-%3").arg(dir, theme).arg(int(scale * 100));
            QVERIFY(img.save(base + QLatin1Char('-') + tag + QStringLiteral(".png")));
        }
    }
    setUiScale(1.0);
    if (tag == QLatin1String("after")) {
        // one picture: a line of text per theme and scale, before on the left, after on the right
        QVector<QPair<QString, QPair<QImage, QImage>>> pairs;
        int w = 0, h = 0;
        const int gap = 22, pad = 12;
        for (const QString &theme : themeIds)
            for (double scale : scales) {
                const QString base = QStringLiteral("%1/bar-%2-%3").arg(dir, theme).arg(int(scale * 100));
                const QImage before(base + QStringLiteral("-before.png")), after(base + QStringLiteral("-after.png"));
                if (before.isNull() || after.isNull())
                    QSKIP("no before pictures: the combined picture needs MX_BAR_TAG=before first");
                pairs.append({QStringLiteral("%1, %2 %").arg(theme).arg(int(scale * 100)), {before, after}});
                w = qMax(w, before.width() + after.width() + 3 * pad);
                h += gap + qMax(before.height(), after.height()) + pad;
            }
        QImage both(w, h + gap, QImage::Format_RGB32);
        both.fill(QColor(0xc0, 0xc0, 0xc0));
        QPainter p(&both);
        QFont f = QApplication::font();
        f.setPixelSize(13);
        p.setFont(f);
        p.setPen(Qt::black);
        int y = 0;
        const int colB = pad, colA = pad + pairs.first().second.first.width() + pad;
        p.drawText(QRect(colB, y, w, gap), Qt::AlignVCenter, QStringLiteral("before (6.11)"));
        p.drawText(QRect(colA, y, w, gap), Qt::AlignVCenter, QStringLiteral("after"));
        y += gap;
        for (const auto &e : pairs) {
            const int colAfter = pad + e.second.first.width() + pad;
            p.drawText(QRect(colB, y, w, gap), Qt::AlignVCenter, e.first);
            y += gap;
            p.drawImage(colB, y, e.second.first);
            p.drawImage(colAfter, y, e.second.second);
            y += qMax(e.second.first.height(), e.second.second.height()) + pad;
        }
        p.end();
        QVERIFY(both.save(dir + QStringLiteral("/percent-before-after.png")));
    }
    QString why;
    QVERIFY2(themes::Manager::instance()->choose(QStringLiteral("classic"), &why), qPrintable(why));
    Colors::instance()->attach(nullptr);
}

// [next-small] pictures of the percentage for a person: the Status column alone at 100 %, four rows (sparse
// 10, 41, 80 % with parts arriving now, 41 % in order), in classic, classic-light and modern-dark, written as
// status-<theme>-<MX_BAR_TAG>.png into MX_BAR_THREE (to put side by side with those of another version). Invented names only.
void TstPieceBar::percentThree()
{
    const QString dir = qEnvironmentVariable("MX_BAR_THREE");
    if (dir.isEmpty())
        QSKIP("MX_BAR_THREE not set");
    const QString tag = qEnvironmentVariable("MX_BAR_TAG", QStringLiteral("now"));
    QDir().mkpath(dir);
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    themes::Manager::instance()->setProfileDir(profile.filePath(QStringLiteral("profile")));
    SimpleSettings s;
    Colors::instance()->attach(&s);
    setUiScale(1.0);
    auto sparse = [](int pct, quint32 seed) {
        QRandomGenerator rng(seed);
        QByteArray st(1200, 0), fi(1200, 0);
        for (int i = 0; i < st.size(); ++i) {
            const quint32 r = rng.bounded(1000);
            if (r < quint32(pct * 10)) st[i] = 2;
            else if (r < quint32(pct * 10) + 30) st[i] = 1;
            else if (rng.bounded(5) == 0) fi[i] = char(rng.bounded(1, 255));
        }
        return qMakePair(st, fi);
    };
    struct Row { int pct; QByteArray st, fi; };
    QVector<Row> rows;
    for (int pct : {10, 41, 80}) {
        const auto m = sparse(pct, quint32(pct));
        rows.append({pct, m.first, m.second});
    }
    {
        QByteArray st(1200, 0), fi(1200, 0);
        for (int i = 0; i < 492; ++i) st[i] = 2;
        for (int i = 492; i < 500; ++i) st[i] = 1;
        fi[500] = char(90);
        rows.append({41, st, fi});
    }
    const int colW = 140;
    for (const QString &theme : {QStringLiteral("classic"), QStringLiteral("classic-light"), QStringLiteral("modern-dark")}) {
        QString why;
        QVERIFY2(themes::Manager::instance()->choose(theme, &why), qPrintable(why));
        QStandardItemModel model(rows.size(), 1);
        model.setHorizontalHeaderLabels({QStringLiteral("Status")});
        for (int i = 0; i < rows.size(); ++i) {
            model.setData(model.index(i, 0), rows[i].pct, ProgressRole);
            model.setData(model.index(i, 0), QString(), Qt::DisplayRole);
            model.setData(model.index(i, 0), rows[i].st, PieceMapRole);
            model.setData(model.index(i, 0), rows[i].fi, PieceFillRole);
        }
        MxListView view;
        view.setModel(&model);
        view.header()->resizeSection(0, colW);
        view.resize(colW + 40, view.header()->height() + view.sizeHintForRow(0) * rows.size() + 20);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCoreApplication::processEvents();
        const QRect first = view.visualRect(model.index(0, 0)), last = view.visualRect(model.index(rows.size() - 1, 0));
        const QImage img = view.viewport()->grab(QRect(first.left(), first.top(), colW, last.bottom() - first.top() + 1)).toImage();
        QVERIFY(img.save(QStringLiteral("%1/status-%2-%3.png").arg(dir, theme, tag)));
    }
    QString why;
    QVERIFY2(themes::Manager::instance()->choose(QStringLiteral("classic"), &why), qPrintable(why));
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

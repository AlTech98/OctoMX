// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/piece_bar.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QHash>
#include <QtGui/QFontMetrics>
#include <QtGui/QImage>
#include <QtGui/QPaintDevice>
#include <QtGui/QPainter>
#include <QtGui/QRegion>

#include <cmath>

#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/format.h"
#include "ui/kit/scale.h"

namespace mx::ui::piecebar {

QVector<Column> columns(const QByteArray &state, const QByteArray &fill, int width)
{
    const int n = int(state.size());
    if (n <= 0 || width < 1)
        return {};
    const bool haveFill = fill.size() == n;
    QVector<Column> out(width);
    // pixel x covers cells [x*n/width, (x+1)*n/width): in units of 1/width cell that is [x*n, (x+1)*n),
    // and cell i is [i*width, (i+1)*width)
    const qint64 W = width, N = n;
    for (int x = 0; x < width; ++x) {
        const qint64 s = x * N, e = (x + 1) * N;
        const int first = int(s / W), last = int(qMin<qint64>(N - 1, (e - 1) / W));
        qint64 done = 0;   // verified share in units of 1/(width*255) cell
        bool all = true, active = false;
        for (int i = first; i <= last; ++i) {
            const qint64 ov = qMin(e, (i + 1) * W) - qMax(s, i * W);
            if (ov <= 0)
                continue;
            const char st = state.at(i);
            // a cell that is not complete never counts as all there, whatever its fill says
            const int f = st == 2 ? 255 : haveFill ? qMin(254, int(quint8(fill.at(i)))) : 0;
            if (st != 2)
                all = false;
            if (st == 1)
                active = true;
            done += ov * f;
        }
        Column &c = out[x];
        c.active = active;
        if (all)
            c.share = 255;
        else if (done > 0)
            c.share = int(qBound<qint64>(qint64(1), (done + N / 2) / N, qint64(254)));
    }
    return out;
}

QVector<Column> incremental(int percent, int width)
{
    if (width < 1)
        return {};
    const int pct = qBound(0, percent, 100);
    const int full = (width * pct + 50) / 100;
    QVector<Column> out(width);
    for (int x = 0; x < full; ++x)
        out[x].share = 255;
    return out;
}

Colors themeColors()
{
    Colors c;
    c.bar = color(keys::colors::ProgressBar);
    c.background = color(keys::colors::ProgressBackground);
    c.active = color(keys::colors::ProgressActive);
    c.text = c.bar;
    return c;
}

int toneLevel(int share)
{
    if (share <= 0)
        return 0;
    if (share >= 255)
        return kTones + 1;
    return 1 + (share - 1) * kTones / 254;   // 1 ... 254 in kTones bins of equal width
}

namespace {

// CIELAB (D65) of an sRGB colour, for distances a person sees
struct Lab { double l, a, b; };
Lab toLab(double r, double g, double b)
{
    auto lin = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    const double R = lin(r), G = lin(g), B = lin(b);
    const double X = (0.4124 * R + 0.3576 * G + 0.1805 * B) / 0.95047;
    const double Y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
    const double Z = (0.0193 * R + 0.1192 * G + 0.9505 * B) / 1.08883;
    auto f = [](double t) { return t > 216.0 / 24389.0 ? std::cbrt(t) : (24389.0 / 27.0 * t + 16.0) / 116.0; };
    const double fx = f(X), fy = f(Y), fz = f(Z);
    return {116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
}
double dist(const Lab &p, const Lab &q) { return std::sqrt((p.l - q.l) * (p.l - q.l) + (p.a - q.a) * (p.a - q.a) + (p.b - q.b) * (p.b - q.b)); }

QColor mixAt(const QColor &from, const QColor &to, double t)
{
    auto ch = [t](int a, int b) { return qBound(0, int(std::lround(a + (b - a) * t)), 255); };
    return QColor(ch(from.red(), to.red()), ch(from.green(), to.green()), ch(from.blue(), to.blue()));
}

QVector<QColor> computeTones(const QColor &bg, const QColor &bar)
{
    // the mix from the background to the bar colour, cut where the steps a person sees are equal (CIELAB
    // distance along the mix): tone i at i/(kTones+1) of the way, so none is the background or the bar
    constexpr int kSamples = 256;
    QVector<double> along(kSamples + 1, 0.0);
    Lab prev = toLab(bg.redF(), bg.greenF(), bg.blueF());
    for (int i = 1; i <= kSamples; ++i) {
        const double t = double(i) / kSamples;
        const Lab cur = toLab(bg.redF() + (bar.redF() - bg.redF()) * t, bg.greenF() + (bar.greenF() - bg.greenF()) * t,
                              bg.blueF() + (bar.blueF() - bg.blueF()) * t);
        along[i] = along[i - 1] + dist(prev, cur);
        prev = cur;
    }
    QVector<QColor> out;
    const double total = along[kSamples];
    for (int k = 1; k <= kTones; ++k) {
        double t = double(k) / (kTones + 1);   // equal colours: no distance, the plain mix
        if (total > 0) {
            const double want = total * k / (kTones + 1);
            int i = 1;
            while (i < kSamples && along[i] < want)
                ++i;
            const double seg = along[i] - along[i - 1];
            t = (double(i - 1) + (seg > 0 ? (want - along[i - 1]) / seg : 0.0)) / kSamples;
        }
        out << mixAt(bg, bar, t);
    }
    return out;
}

} // namespace

QVector<QColor> tones(const Colors &c)
{
    // painted for every row every second: the last pair of colours is kept (GUI thread only)
    static QRgb lastBg = 0, lastBar = 0;
    static QVector<QColor> last;
    if (last.isEmpty() || lastBg != c.background.rgb() || lastBar != c.bar.rgb()) {
        last = computeTones(c.background, c.bar);
        lastBg = c.background.rgb();
        lastBar = c.bar.rgb();
    }
    return last;
}


QColor partialColor(const Colors &c, int share)
{
    const int level = toneLevel(qBound(1, share, 254));
    return tones(c).value(level - 1);
}

QColor textOverActive(const Colors &c)
{
    const double bg = mx::ui::Colors::contrast(c.background, c.active);
    const double bar = mx::ui::Colors::contrast(c.bar, c.active);
    if (qMax(bg, bar) >= 4.5)
        return bg >= bar ? c.background : c.bar;
    const QColor black(0, 0, 0), white(255, 255, 255);
    return mx::ui::Colors::contrast(black, c.active) >= mx::ui::Colors::contrast(white, c.active) ? black : white;
}

double textFloor(const Colors &c)
{
    const QColor text = c.text.isValid() ? c.text : c.bar;
    return qMin(4.5, qMin(mx::ui::Colors::contrast(text, c.background), mx::ui::Colors::contrast(c.background, c.bar)));
}

QColor partColor(const Colors &c, int kind)
{
    if (kind <= 0)
        return c.background;
    if (kind > kTones)
        return c.bar;
    return tones(c).at(kind - 1);
}

namespace {

TextPens choosePens(const Colors &c, quint32 kinds)
{
    // every way to cut the parts under the text into the ones nearer the background (low) and the ones nearer
    // the bar colour (high), each with one colour of four: the score is the lowest contrast of a pen with a part
    // it lies on. The classic pair (the text colour low, the background colour high) wins while it scores at
    // least textFloor or as well as the best; else the best score, the classic colours first among equals.
    const QColor textPen = c.text.isValid() ? c.text : c.bar;
    const QColor cand[4] = {textPen, c.background, QColor(0, 0, 0), QColor(255, 255, 255)};
    double con[4][kTones + 2];
    for (int k = 0; k <= kTones + 1; ++k) {
        const QColor part = partColor(c, k);
        for (int i = 0; i < 4; ++i)
            con[i][k] = mx::ui::Colors::contrast(cand[i], part);
    }
    const double floor = textFloor(c);
    TextPens best;
    double bestScore = -1, classicScore = -1;
    int bestRank = 99;
    TextPens classic;
    for (int split = -1; split <= kTones + 1; ++split) {
        for (int lo = 0; lo < 4; ++lo) {
            for (int hi = 0; hi < 4; ++hi) {
                double score = 1e9;
                for (int k = 0; k <= kTones + 1; ++k)
                    if (kinds & (1u << k))
                        score = qMin(score, k <= split ? con[lo][k] : con[hi][k]);
                const int rank = (lo == 0 ? 0 : 2) + (hi == 1 ? 0 : 1);   // 0: the classic pair
                if (rank == 0 && score > classicScore) {
                    classicScore = score;
                    classic = {cand[lo], cand[hi], split};
                }
                if (score > bestScore + 1e-9 || (score > bestScore - 1e-9 && rank < bestRank)) {
                    bestScore = score;
                    bestRank = rank;
                    best = {cand[lo], cand[hi], split};
                }
            }
        }
    }
    return classicScore >= qMin(floor, bestScore) - 1e-9 ? classic : best;
}

} // namespace

TextPens textPens(const Colors &c, quint32 kinds)
{
    // a few hundred rows a second ask: the answers for the last colours are kept by the set of parts (GUI thread)
    static QRgb bg = 0, bar = 0, text = 0;
    static QHash<quint32, TextPens> cache;
    const QColor tc = c.text.isValid() ? c.text : c.bar;
    if (bg != c.background.rgb() || bar != c.bar.rgb() || text != tc.rgb()) {
        cache.clear();
        bg = c.background.rgb();
        bar = c.bar.rgb();
        text = tc.rgb();
    }
    auto it = cache.constFind(kinds);
    if (it != cache.constEnd())
        return *it;
    const TextPens t = choosePens(c, kinds);
    cache.insert(kinds, t);
    return t;
}

int lineWidth(int percent, int width)
{
    if (percent < 0 || percent >= 100 || width < 2)
        return -1;
    if (percent == 0)
        return 0;
    return qBound(1, (width * percent + 50) / 100, width - 1);
}

Geometry geometry(const QRect &cell)
{
    // measured on web/transfers_page_354b3.png: a 6-px block at the cell's left edge, a 2-px gap, the
    // bar from row top + 2 to the row bottom; [ui-i] the bar now runs to the cell's right text margin
    Geometry g;
    const int top = cell.top() + S(2), h = cell.bottom() - top + 1;
    if (h <= 0 || cell.width() <= 0)
        return g;
    const int right = cell.right() - S(2);
    const int t = uiLine();
    int left = cell.left();
    if (right - left + 1 >= S(8) + S(12)) {   // room for the block and a bar of a few pixels
        g.block = QRect(left, top, S(6), h);
        left += S(8);
    }
    g.frame = QRect(left, top, qMax(0, right - left + 1), h);
    if (g.frame.width() <= 0)
        g.frame = QRect();
    g.inner = g.frame.adjusted(t, t, -t, -t);
    if (g.inner.width() <= 0 || g.inner.height() <= 0)
        g.inner = QRect();
    // [bar-1] the progress line: kLineDesignPx high along the bottom of the inner part, one chrome line of the
    // background between it and the map; only when at least 4 design pixels of map stay above it
    const int lh = S(kLineDesignPx), gap = t;
    if (!g.inner.isEmpty() && g.inner.height() - lh - gap >= S(4)) {
        g.line = QRect(g.inner.left(), g.inner.bottom() - lh + 1, g.inner.width(), lh);
        g.map = QRect(g.inner.left(), g.inner.top(), g.inner.width(), g.inner.height() - lh - gap);
    }
    return g;
}

void paint(QPainter *p, const QRect &cell, const QVector<Column> &cols, const QString &text, const Colors &c, int linePercent)
{
    const Geometry g = geometry(cell);
    if (g.frame.isEmpty())
        return;
    if (!g.block.isEmpty())
        p->fillRect(g.block, c.bar);
    p->fillRect(g.frame, c.background);
    // the outline: one chrome line in the bar colour (as the classic bar)
    const int t = uiLine();
    p->fillRect(QRect(g.frame.left(), g.frame.top(), g.frame.width(), t), c.bar);
    p->fillRect(QRect(g.frame.left(), g.frame.bottom() - t + 1, g.frame.width(), t), c.bar);
    p->fillRect(QRect(g.frame.left(), g.frame.top(), t, g.frame.height()), c.bar);
    p->fillRect(QRect(g.frame.right() - t + 1, g.frame.top(), t, g.frame.height()), c.bar);

    const QRect in = g.inner;
    const int lw = g.line.isEmpty() ? -1 : lineWidth(linePercent, g.line.width());
    const QRect area = lw >= 0 ? g.map : in;   // where the columns go

    // the text first measured, so that only what lies under it is remembered (a few rectangles per row)
    QString shown;
    QRect textRect, under;
    if (!text.isEmpty()) {
        const QFontMetrics fm(p->font());
        shown = fmt::elide(text, fm, qMax(0, g.frame.width() - 2 * t - S(2)));
        textRect = QRect(g.frame.left(), cell.top(), g.frame.width(), cell.height());
        const int tw = fm.horizontalAdvance(shown) + 2;
        under = QRect(textRect.center().x() - tw / 2 - 1, textRect.top(), tw + 2, textRect.height()) & textRect;
    }
    // the parts under the text, in the order they are painted (a later one lies over an earlier one), each
    // with its kind (0 missing ... kTones + 1 verified, -1 arriving now); their pens are chosen together below
    struct Part { QRect r; int kind; };
    QVector<Part> parts;
    quint32 kinds = 0;
    auto addUnder = [&](const QRect &r, int kind) {
        if (shown.isEmpty())
            return;
        const QRect a = r & under;
        if (a.isEmpty())
            return;
        parts.append({a, kind});
        if (kind >= 0)
            kinds |= 1u << kind;
    };
    addUnder(under, 0);
    for (const QRect &o : {QRect(g.frame.left(), g.frame.top(), g.frame.width(), t),
                           QRect(g.frame.left(), g.frame.bottom() - t + 1, g.frame.width(), t),
                           QRect(g.frame.left(), g.frame.top(), t, g.frame.height()),
                           QRect(g.frame.right() - t + 1, g.frame.top(), t, g.frame.height())})
        addUnder(o, kTones + 1);
    if (!area.isEmpty() && cols.size() == area.width()) {
        // one row of pixels, stretched to the height of the bar: one drawing per bar, however many runs of
        // colour it has (a sparse torrent has one every few pixels)
        const QVector<QColor> tn = tones(c);
        QRgb kindRgb[kTones + 3];
        kindRgb[0] = c.background.rgb();
        for (int k = 1; k <= kTones; ++k)
            kindRgb[k] = tn.at(k - 1).rgb();
        kindRgb[kTones + 1] = c.bar.rgb();
        kindRgb[kTones + 2] = c.active.rgb();
        auto kind = [](const Column &col) { return col.active ? kTones + 2 : toneLevel(col.share); };
        QImage row(cols.size(), 1, QImage::Format_RGB32);
        QRgb *px = reinterpret_cast<QRgb *>(row.scanLine(0));
        for (int x = 0; x < cols.size(); ++x)
            px[x] = kindRgb[kind(cols.at(x))];
        p->drawImage(area, row);
        // what lies under the text: runs of equal kind, only there
        if (!shown.isEmpty()) {
            const int x0 = qMax(0, under.left() - area.left()), x1 = qMin(int(cols.size()) - 1, under.right() - area.left());
            for (int x = x0; x <= x1;) {
                const int k = kind(cols.at(x));
                int y = x + 1;
                while (y <= x1 && kind(cols.at(y)) == k)
                    ++y;
                if (k > 0)
                    addUnder(QRect(area.left() + x, area.top(), y - x, area.height()), k == kTones + 2 ? -1 : k);
                x = y;
            }
        }
    }
    if (lw >= 0) {
        // [bar-1] the whole download at one look: the bar colour from the left to the percentage
        if (lw > 0) {
            const QRect done(g.line.left(), g.line.top(), lw, g.line.height());
            p->fillRect(done, c.bar);
            addUnder(done, kTones + 1);
        }
    }
    if (shown.isEmpty())
        return;
    // the text, centred over the bar as the classic one, in the colour each part asks for: drawn once as a
    // mask over the part of the bar under it, then that part's colours put through the mask (one text drawing
    // per row, not one per colour through a clip)
    const QSize sz = under.size();
    if (sz.isEmpty())
        return;
    const TextPens tp = textPens(c, kinds);
    const QColor overActive = textOverActive(c);
    QVector<QPair<QRect, QColor>> pens;
    for (const Part &e : parts)
        pens.append({e.r, e.kind < 0 ? overActive : e.kind <= tp.split ? tp.low : tp.high});
    if (!p->device() || p->device()->devicePixelRatioF() != 1.0) {
        // a device with more pixels than points (a Mac's Retina screen): the text drawn once per part through
        // a clip rectangle, in paint order, so that the glyphs stay as sharp as the device draws them
        p->save();
        for (const auto &e : pens) {
            p->setClipRect(e.first);
            p->setPen(e.second);
            p->drawText(textRect, Qt::AlignCenter, shown);
        }
        p->restore();
        return;
    }
    // the colour of each pixel under the text (the parts in paint order), without a painter
    static QImage colours;   // kept between rows (GUI thread only)
    if (colours.width() < sz.width() || colours.height() < sz.height())
        colours = QImage(sz.expandedTo(colours.size()), QImage::Format_ARGB32_Premultiplied);
    for (const auto &e : pens) {
        const QRect r = e.first.translated(-under.topLeft());
        const QRgb v = e.second.rgb() | 0xff000000u;
        for (int y = r.top(); y <= r.bottom(); ++y) {
            QRgb *line = reinterpret_cast<QRgb *>(colours.scanLine(y));
            for (int x = r.left(); x <= r.right(); ++x)
                line[x] = v;
        }
    }
    // the glyphs, drawn once for each text, font and size: the same "41%" in many rows and every second
    static QHash<QString, QImage> masks;
    const QString key = shown + QChar(0x1f) + p->font().key() + QChar(0x1f) + QString::number(sz.width()) + QLatin1Char('x')
                        + QString::number(sz.height()) + QLatin1Char('/') + QString::number(textRect.width()) + QLatin1Char('x')
                        + QString::number(textRect.height()) + QLatin1Char('/') + QString::number(int(p->renderHints()));
    QImage mask = masks.value(key);
    if (mask.isNull()) {
        mask = QImage(sz, QImage::Format_ARGB32_Premultiplied);
        mask.fill(Qt::transparent);
        QPainter mp(&mask);
        mp.setFont(p->font());
        mp.setRenderHints(p->renderHints());
        mp.setPen(Qt::black);
        mp.drawText(textRect.translated(-under.topLeft()), Qt::AlignCenter, shown);
        mp.end();
        if (masks.size() >= 512)
            masks.clear();
        masks.insert(key, mask);
    }
    // the glyphs' coverage (the mask's alpha) times the colour of the part under them
    QImage out(sz, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < sz.height(); ++y) {
        const QRgb *m = reinterpret_cast<const QRgb *>(mask.constScanLine(y));
        const QRgb *col = reinterpret_cast<const QRgb *>(colours.constScanLine(y));
        QRgb *o = reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x = 0; x < sz.width(); ++x) {
            const int a = qAlpha(m[x]);
            o[x] = a == 0 ? 0u : a == 255 ? col[x]
                                      : qRgba(qRed(col[x]) * a / 255, qGreen(col[x]) * a / 255, qBlue(col[x]) * a / 255, a);
        }
    }
    p->drawImage(under.topLeft(), out);
}

int activeRuns(const QByteArray &state)
{
    int runs = 0;
    bool in = false;
    for (char st : state) {
        const bool a = st == 1;
        if (a && !in)
            ++runs;
        in = a;
    }
    return runs;
}

QString tipLine(qint64 done, qint64 size, const QByteArray &state)
{
    QString line;
    if (size > 0)
        line = QCoreApplication::translate("PieceBar", "%1 of %2 (%3 %)").arg(fmt::size(done), fmt::size(size)).arg(fmt::percentInt(done, size));
    else
        line = fmt::size(done);
    const int runs = activeRuns(state);
    if (runs > 0)
        line += QCoreApplication::translate("PieceBar", ", %n part(s) downloading", nullptr, runs);
    return line;
}

QString legendLine()
{
    //: [bar-1] one line of the tool tip of the Status column (Transfers) of a download whose bar is a map of the file.
    //: "line": the thin line along the bottom of the bar, as long as the part of the whole download that is there;
    //: "full colour": the bar colour (blue in both themes); "fainter shades": the 7 tones between the bar colour and
    //: the background; "background": the bar's empty colour (black or white by the theme). The colours can be the
    //: user's own (Settings, Appearance), so the line names only green, the default of "Parts Arriving Now"
    return QCoreApplication::translate("PieceBar", "The line along the bottom is the whole download; above it, the full colour is "
                                                   "complete, fainter shades are partly complete, green is arriving now and the "
                                                   "background is missing.");
}

} // namespace mx::ui::piecebar

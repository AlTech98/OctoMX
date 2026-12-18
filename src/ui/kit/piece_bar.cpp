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
    c.text = color(keys::colors::ListText);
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

QColor partColor(const Colors &c, int kind)
{
    if (kind <= 0)
        return c.background;
    if (kind > kTones)
        return c.bar;
    return tones(c).at(kind - 1);
}

TextInk textInk(const Colors &c)
{
    // [next-small] one colour for the whole text, the text colour of the bar (the percentage in the list's, a
    // status in its own colour), with an outline that the fill reads on: the bar's background where the two differ
    // enough, so that on a plain empty bar the outline cannot be seen and the text is the classic one; else black or
    // white, the one that differs more (at least 4.58:1 against any colour)
    const QColor fill = c.text.isValid() ? c.text : c.bar;
    if (mx::ui::Colors::contrast(fill, c.background) >= kInkContrast)
        return {fill, c.background};
    const QColor black(0, 0, 0), white(255, 255, 255);
    return {fill, mx::ui::Colors::contrast(fill, black) >= mx::ui::Colors::contrast(fill, white) ? black : white};
}

int outlinePx(double devicePixelRatio)
{
    // 1 px at 100 %, as the chrome lines (uiLine): 1 up to 150 %, 2 at 200 %; in pixels of the device
    return qMax(1, int(std::floor(uiScale() * qMax(1.0, devicePixelRatio) + 0.25)));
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

    // the text first measured: its box, widened by its outline
    QString shown;
    QRect textRect, under;
    const double dpr = p->device() ? qMax(1.0, p->device()->devicePixelRatioF()) : 1.0;
    const int ow = outlinePx(dpr);                                   // device pixels
    const int pad = int(std::ceil(ow / dpr)) + 1;                    // the same in points, and one for the edge
    if (!text.isEmpty()) {
        const QFontMetrics fm(p->font());
        shown = fmt::elide(text, fm, qMax(0, g.frame.width() - 2 * t - S(2)));
        textRect = QRect(g.frame.left(), cell.top(), g.frame.width(), cell.height());
        const int tw = fm.horizontalAdvance(shown) + 2;
        under = QRect(textRect.center().x() - tw / 2 - pad, textRect.top(), tw + 2 * pad, textRect.height()) & textRect;
    }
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
        QImage row(cols.size(), 1, QImage::Format_RGB32);
        QRgb *px = reinterpret_cast<QRgb *>(row.scanLine(0));
        for (int x = 0; x < cols.size(); ++x)
            px[x] = kindRgb[cols.at(x).active ? kTones + 2 : toneLevel(cols.at(x).share)];
        p->drawImage(area, row);
    }
    if (lw > 0) {
        // [bar-1] the whole download at one look: the bar colour from the left to the percentage
        p->fillRect(QRect(g.line.left(), g.line.top(), lw, g.line.height()), c.bar);
    }
    if (shown.isEmpty() || under.isEmpty())
        return;
    // [next-small] the text, centred over the bar as the classic one: the whole of it in one colour with an outline
    // (textInk), whatever lies under it. Before, each pixel of a glyph took the colour of the part under it, and over
    // a sparse torrent one digit changed colour several times ("impossible to read"). The glyphs, their outline and
    // the two colours are put together once for each text, font, size and pair of colours, in pixels of the device
    // (sharp on a Mac's Retina screen too), and drawn as one picture: the same "41%" in many rows and every second.
    const TextInk ink = textInk(c);
    static QHash<QString, QImage> pictures;   // kept between rows (GUI thread only)
    const QString key = shown + QChar(0x1f) + p->font().key() + QChar(0x1f) + QString::number(under.width()) + QLatin1Char('x')
                        + QString::number(under.height()) + QLatin1Char('/') + QString::number(textRect.width()) + QLatin1Char('x')
                        + QString::number(textRect.height()) + QLatin1Char('/') + QString::number(int(p->renderHints()))
                        + QLatin1Char('/') + QString::number(dpr) + QLatin1Char('/') + QString::number(ow) + QLatin1Char('/')
                        + QString::number(ink.fill.rgb(), 16) + QLatin1Char('/') + QString::number(ink.outline.rgb(), 16);
    QImage pic = pictures.value(key);
    if (pic.isNull()) {
        const QSize dev(int(std::ceil(under.width() * dpr)), int(std::ceil(under.height() * dpr)));
        QImage mask(dev, QImage::Format_ARGB32_Premultiplied);
        mask.fill(Qt::transparent);
        mask.setDevicePixelRatio(dpr);
        {
            QPainter mp(&mask);
            mp.setFont(p->font());
            mp.setRenderHints(p->renderHints());
            mp.setPen(Qt::black);
            mp.drawText(textRect.translated(-under.topLeft()), Qt::AlignCenter, shown);
        }
        // the outline: the glyphs' coverage spread by ow pixels (a round pen), full wherever a glyph pixel at least a
        // quarter covered is near, so that no part of the bar touches the fill of a glyph
        const int w = dev.width(), h = dev.height();
        QVector<quint8> a(w * h), o(w * h, 0);
        for (int y = 0; y < h; ++y) {
            const QRgb *m = reinterpret_cast<const QRgb *>(mask.constScanLine(y));
            for (int x = 0; x < w; ++x)
                a[y * w + x] = quint8(qAlpha(m[x]));
        }
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int v = a[y * w + x];
                if (v == 0)
                    continue;
                for (int dy = -ow; dy <= ow; ++dy)
                    for (int dx = -ow; dx <= ow; ++dx) {
                        const int xx = x + dx, yy = y + dy;
                        if (xx < 0 || yy < 0 || xx >= w || yy >= h || dx * dx + dy * dy > ow * ow + ow)
                            continue;
                        quint8 &d = o[yy * w + xx];
                        d = qMax<int>(d, v);
                    }
            }
        pic = QImage(dev, QImage::Format_ARGB32_Premultiplied);
        const int fr = ink.fill.red(), fg = ink.fill.green(), fb = ink.fill.blue();
        const int lr = ink.outline.red(), lg = ink.outline.green(), lb = ink.outline.blue();
        for (int y = 0; y < h; ++y) {
            QRgb *out = reinterpret_cast<QRgb *>(pic.scanLine(y));
            for (int x = 0; x < w; ++x) {
                const int ga = a[y * w + x];                               // the glyph
                const int oa = qMin(255, o[y * w + x] * 4);                // its outline, full from a quarter
                // the outline over the bar, then the glyph over that: one premultiplied picture
                const int ob = oa * (255 - ga) / 255;                      // what of the outline still shows
                const int al = ga + ob;
                out[x] = qRgba((fr * ga + lr * ob) / 255, (fg * ga + lg * ob) / 255, (fb * ga + lb * ob) / 255, qMin(255, al));
            }
        }
        pic.setDevicePixelRatio(dpr);
        if (pictures.size() >= 512)
            pictures.clear();
        pictures.insert(key, pic);
    }
    p->drawImage(under.topLeft(), pic);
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

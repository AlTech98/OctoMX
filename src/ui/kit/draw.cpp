// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/draw.h"

#include <QtGui/QFontMetrics>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtGui/QPixmap>
#include <QtCore/QHash>

#include "ui/kit/colors.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_manager.h"

namespace mx::ui::draw {

void edge(QPainter *p, const QRect &r, const QColor &tl, const QColor &br)
{
    if (r.width() <= 0 || r.height() <= 0)
        return;
    // [ui-e] one chrome line = uiLine() device pixels, the same on every side
    const int t = uiLine();
    p->fillRect(QRect(r.left(), r.top(), r.width(), t), tl);
    p->fillRect(QRect(r.left(), r.top(), t, r.height()), tl);
    p->fillRect(QRect(r.left(), r.bottom() - t + 1, r.width(), t), br);
    p->fillRect(QRect(r.right() - t + 1, r.top(), t, r.height()), br);
}

int lw()
{
    return uiLine();
}

QRect inset(const QRect &r, int lines)
{
    const int d = lines * uiLine();
    return r.adjusted(d, d, -d, -d);
}

int baselineFor(int top, int height)
{
    if (isScaled()) {   // [ui-e] the measured offsets belong to the 11-px face: centre other sizes
        const QFontMetrics fm(normalFont());
        return top + (height - fm.height()) / 2 + fm.ascent();
    }
    return top + (height - 12) / 2 + 11;
}

void text(QPainter *p, const QRect &r, int hAlign, const QString &s)
{
    const QFontMetrics fm(p->font());
    const int w = fm.horizontalAdvance(s);
    int x = r.left();
    if (hAlign & Qt::AlignRight)
        x = r.right() + 1 - w;
    else if (hAlign & Qt::AlignHCenter)
        x = r.left() + (r.width() - w) / 2;
    // the measured baseline of Tahoma 8 pt; any other (Settings ▸ Appearance) font is centred
    const int base = fm.ascent() <= 11 && fm.height() <= 13 ? baselineFor(r.top(), r.height())
                                                             : r.top() + (r.height() - fm.height()) / 2 + fm.ascent();
    p->drawText(QPoint(x, base), s);
}

bool flat()
{
    return themes::flat();
}

int radius()
{
    return flat() ? S(themes::shape().radius) : 0;
}

int borderWidth()
{
    return themes::shape().border * uiLine();
}

QColor mix(const QColor &a, const QColor &b, double amount)
{
    const double k = qBound(0.0, amount, 1.0);
    return QColor::fromRgbF(float(a.redF() * (1 - k) + b.redF() * k), float(a.greenF() * (1 - k) + b.greenF() * k),
                            float(a.blueF() * (1 - k) + b.blueF() * k), float(a.alphaF() * (1 - k) + b.alphaF() * k));
}

void picture(QPainter *p, const QRect &r, const themes::Picture &pic)
{
    if (pic.isNull() || r.isEmpty())
        return;
    switch (pic.mode) {
    case themes::Picture::Stretch:
        p->save();
        p->setRenderHint(QPainter::SmoothPixmapTransform, true);
        p->drawImage(r, pic.image);
        p->restore();
        break;
    case themes::Picture::Center:
        p->drawImage(r.left() + (r.width() - pic.image.width()) / 2, r.top() + (r.height() - pic.image.height()) / 2, pic.image);
        break;
    case themes::Picture::Tile: {
        // converted once per picture and theme
        static QHash<qint64, QPixmap> cache;
        static int gen = -1;
        if (gen != themes::generation()) {
            cache.clear();
            gen = themes::generation();
        }
        auto it = cache.find(pic.image.cacheKey());
        if (it == cache.end())
            it = cache.insert(pic.image.cacheKey(), QPixmap::fromImage(pic.image));
        p->drawTiledPixmap(r, *it, QPoint(0, 0));
        break;
    }
    }
}

void outline(QPainter *p, const QRect &r, const QColor &c, int rad, int width)
{
    panel(p, r, QColor(), c, rad, width);
}

void panel(QPainter *p, const QRect &r, const QColor &fill, const QColor &border, int rad, int width)
{
    if (r.width() <= 0 || r.height() <= 0)
        return;
    rad = qMin(rad, qMin(r.width(), r.height()) / 2);
    if (rad <= 0) {   // square: pixel-exact rectangles, no antialiasing
        if (fill.isValid())
            p->fillRect(r, fill);
        if (border.isValid() && width > 0) {
            p->fillRect(QRect(r.left(), r.top(), r.width(), width), border);
            p->fillRect(QRect(r.left(), r.bottom() - width + 1, r.width(), width), border);
            p->fillRect(QRect(r.left(), r.top(), width, r.height()), border);
            p->fillRect(QRect(r.right() - width + 1, r.top(), width, r.height()), border);
        }
        return;
    }
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    const double h = border.isValid() && width > 0 ? width / 2.0 : 0.0;
    const QRectF rf = QRectF(r).adjusted(h, h, -h, -h);
    p->setPen(border.isValid() && width > 0 ? QPen(border, width) : QPen(Qt::NoPen));
    p->setBrush(fill.isValid() ? QBrush(fill) : QBrush(Qt::NoBrush));
    p->drawRoundedRect(rf, rad - h, rad - h);
    p->restore();
}

void thinRaised(QPainter *p, const QRect &r)
{
    if (flat()) {   // [theme-1]
        outline(p, r, chrome::Border, 0, borderWidth());
        return;
    }
    edge(p, r, chrome::Light, chrome::Shadow);
}

void thinSunken(QPainter *p, const QRect &r)
{
    if (flat()) {
        outline(p, r, chrome::Border, 0, borderWidth());
        return;
    }
    edge(p, r, chrome::Shadow, chrome::Light);
}

void thinSelected(QPainter *p, const QRect &r)
{
    if (flat()) {
        outline(p, r, chrome::Accent, 0, borderWidth());
        return;
    }
    edge(p, r, chrome::Shadow, chrome::Light);
    const int t = uiLine();
    const QRect in = inset(r, 1);
    p->fillRect(QRect(in.left(), in.bottom() - t + 1, in.width(), t), chrome::Face);
    p->fillRect(QRect(in.right() - t + 1, in.top(), t, in.height()), chrome::Face);
}

void buttonRaised(QPainter *p, const QRect &r)
{
    if (flat()) {
        outline(p, r, chrome::Border, 0, borderWidth());
        return;
    }
    edge(p, r, chrome::Light, chrome::DarkShadow);
    edge(p, inset(r, 1), chrome::Face, chrome::Shadow);
}

void buttonPressed(QPainter *p, const QRect &r)
{
    if (flat()) {
        outline(p, r, chrome::Accent, 0, borderWidth());
        return;
    }
    edge(p, r, chrome::DarkShadow, chrome::DarkShadow);
    edge(p, inset(r, 1), chrome::Shadow, chrome::Shadow);
}

// [theme-1] flat: the 2-line frame becomes an outline and a ring of the field's own background
void flatFrame(QPainter *p, const QRect &r, const QColor &inner)
{
    const int bw = qMin(borderWidth(), 2 * uiLine());
    const QRect in = r.adjusted(bw, bw, -bw, -bw);
    const int ring = 2 * uiLine() - bw;
    if (ring > 0)
        outline(p, in, inner.isValid() ? inner : chrome::Base, 0, ring);
    outline(p, r, chrome::Border, 0, bw);
}

void fieldSunken(QPainter *p, const QRect &r, const QColor &inner)
{
    if (flat()) {
        flatFrame(p, r, inner);
        return;
    }
    edge(p, r, chrome::Shadow, chrome::Light);
    edge(p, inset(r, 1), chrome::DarkShadow, chrome::Face);
}

void newsEdge(QPainter *p, const QRect &r, const QColor &inner)
{
    if (flat()) {
        flatFrame(p, r, inner);
        return;
    }
    edge(p, r, chrome::Shadow, chrome::Shadow);
    edge(p, inset(r, 1), chrome::DarkShadow, chrome::DarkShadow);
}

void etchedHLine(QPainter *p, int x0, int x1, int y)
{
    const int t = uiLine();
    if (flat()) {   // [theme-1] one line of the outline colour
        p->fillRect(QRect(x0, y, x1 - x0 + 1, t), chrome::Border);
        p->fillRect(QRect(x0, y + t, x1 - x0 + 1, t), chrome::Face);
        return;
    }
    p->fillRect(QRect(x0, y, x1 - x0 + 1, t), chrome::Shadow);
    p->fillRect(QRect(x0, y + t, x1 - x0 + 1, t), chrome::Light);
}

void dither(QPainter *p, const QRect &r, const QColor &a, const QColor &b)
{
    // Pattern anchored to absolute device coordinates, as Windows does.
    // [ui-e] at larger scales the checkerboard cells are uiLine() pixels wide
    const int t = uiLine();
    QImage img(2 * t, 2 * t, QImage::Format_RGB32);
    img.fill(b.rgb());
    for (int y = 0; y < t; ++y)
        for (int x = 0; x < t; ++x) {
            img.setPixel(x, y, a.rgb());
            img.setPixel(t + x, t + y, a.rgb());
        }
    QBrush br(img);
    p->save();
    p->setBrushOrigin(0, 0);
    p->fillRect(r, br);
    p->restore();
}

} // namespace mx::ui::draw

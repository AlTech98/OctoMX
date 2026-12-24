// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/pages/maps/map_draw.h"

#include <QtCore/QHash>
#include <QtCore/QObject>
#include <QtGui/QPainter>

#include <cmath>

#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/scale.h"

namespace mx::ui::mapdraw {

QRectF dot(QPainter *p, const QPointF &c, double size, const QColor &color, Shape shape)
{
    const double s = qMax(size, double(S(3)));
    const QRectF a(c.x() - s / 2, c.y() - s / 2, s, s);
    const double w = uiLine();
    p->save();
    const bool round = shape == Shape::Full || shape == Shape::Ring;
    p->setRenderHint(QPainter::Antialiasing, round);
    if (shape == Shape::Full || shape == Shape::Square) {
        p->setPen(Qt::NoPen);
        p->setBrush(color);
        round ? p->drawEllipse(a) : p->drawRect(a);
    } else {
        p->setPen(QPen(color, w));
        p->setBrush(Qt::NoBrush);
        const QRectF in = a.adjusted(w / 2, w / 2, -w / 2, -w / 2);
        round ? p->drawEllipse(in) : p->drawRect(in);
    }
    p->restore();
    return a;
}

double sizeOf(qint64 value, qint64 most, double minPx, double maxPx)
{
    if (value <= 0 || most <= 0)
        return minPx;
    const double share = std::log1p(double(qMin(value, most))) / std::log1p(double(most));
    return minPx + (maxPx - minPx) * share;
}

double angleOf(const QByteArray &place, const QString &id, int skipBits)
{
    quint64 v = 0;
    if (place.size() >= 4) {
        for (int i = 0; i < 8; ++i)
            v = (v << 8) | (i < place.size() ? quint8(place.at(i)) : 0);
        v = skipBits >= 64 ? 0 : v << skipBits;
    } else {
        v = 1469598103934665603ull;           // FNV-1a: the same in every run, unlike qHash
        for (const char c : id.toUtf8())
            v = (v ^ quint8(c)) * 1099511628211ull;
        v ^= v >> 29;
        v *= 0xbf58476d1ce4e5b9ull;
    }
    return double(v >> 32) / 4294967296.0 * 2.0 * M_PI;
}

int sharedBits(const QByteArray &place)
{
    int n = 0;
    for (const char c : place) {
        const quint8 b = quint8(c);
        if (b == 0) {
            n += 8;
            continue;
        }
        for (int i = 7; i >= 0 && !(b >> i & 1); --i)
            ++n;
        break;
    }
    return n;
}

bool Labels::put(const QRectF &d, const QString &text, const QColor &color)
{
    if (text.isEmpty())
        return false;
    const QFontMetrics fm(m_p->font());
    const double w = fm.horizontalAdvance(text) + S(2), h = fm.height();
    const QPointF spots[] = {
        {d.center().x() - w / 2, d.bottom() + S(1)}, {d.center().x() - w / 2, d.top() - S(1) - h},
        {d.right() + S(3), d.center().y() - h / 2},  {d.left() - S(3) - w, d.center().y() - h / 2},
    };
    for (const QPointF &s : spots) {
        const QRectF a(s, QSizeF(w, h));
        if (!QRectF(m_bounds).contains(a))
            continue;
        bool free = true;
        for (const QRectF &u : std::as_const(m_used))
            if (u.intersects(a) && u != d) {
                free = false;
                break;
            }
        if (!free)
            continue;
        m_p->setPen(color);
        draw::text(m_p, a.toAlignedRect(), Qt::AlignHCenter, text);
        m_used << a;
        return true;
    }
    return false;
}

qint64 niceMax(qint64 v)
{
    for (qint64 mag = 1; mag < Q_INT64_C(1000000000000000000); mag *= 10)
        for (int m : {1, 2, 5})
            if (mag * m >= v)
                return mag * m;
    return v;
}

void bars(QPainter *p, const QRect &r, const QList<Bar> &rows, bool sideBySide, QList<MapHit> *hits)
{
    if (rows.isEmpty())
        return;
    const QFontMetrics fm(p->font());
    int labelW = 0, numberW = 0;
    qint64 most = 1;
    for (const Bar &b : rows) {
        labelW = qMax(labelW, fm.horizontalAdvance(b.label));
        qint64 sum = 0;
        for (const qint64 v : b.values) {
            sum += v;
            if (sideBySide) {
                most = qMax(most, v);
                numberW = qMax(numberW, fm.horizontalAdvance(fmt::number(v)));
            }
        }
        if (!sideBySide) {
            most = qMax(most, sum);
            numberW = qMax(numberW, fm.horizontalAdvance(fmt::number(sum)));
        }
    }
    labelW = qMin(labelW, r.width() * 2 / 5);
    const int left = r.left() + S(4) + labelW + S(6), right = r.right() - S(6) - numberW - S(4);
    int lines = 1;
    if (sideBySide)
        for (const Bar &b : rows)
            lines = qMax(lines, int(b.values.size()));
    // below this height the rows at the end are left out: a bar that cannot be read says nothing
    const int least = qMax(fm.height(), lines * (S(5) + uiLine()));
    const int shown = qMin(int(rows.size()), qMax(1, (r.height() - S(4)) / least));
    const int pitch = qBound(least, (r.height() - S(4)) / shown, qMax(least, lines * S(14)));
    for (int i = 0; i < shown; ++i) {
        const Bar &b = rows.at(i);
        const QRect row(r.left(), r.top() + S(2) + i * pitch, r.width(), pitch);
        p->setPen(color(keys::colors::GraphText));
        draw::text(p, QRect(r.left() + S(4), row.top(), labelW, row.height()), Qt::AlignRight, fmt::elide(b.label, fm, labelW));
        const int span = qMax(1, right - left);
        if (sideBySide) {
            const int h = (pitch - uiLine() * (lines + 1)) / lines;
            for (int k = 0; k < b.values.size(); ++k) {
                const QColor c = color(b.colorKeys.value(k));
                const QRect bar(left, row.top() + uiLine() + k * (h + uiLine()), int(double(b.values.at(k)) / most * span), h);
                p->fillRect(bar, c);
                p->setPen(c);
                if (h >= fm.ascent() - S(2) || b.values.size() == 1 || pitch >= lines * fm.height())
                    draw::text(p, QRect(right + S(4), bar.top() - S(2), numberW + S(4), h + S(4)), Qt::AlignRight, fmt::number(b.values.at(k)));
            }
        } else {
            int x = left;
            qint64 sum = 0;
            const int h = qMax(S(5), pitch - S(4));
            for (int k = 0; k < b.values.size(); ++k) {
                sum += b.values.at(k);
                const int end = left + int(double(sum) / most * span);
                p->fillRect(QRect(x, row.top() + (pitch - h) / 2, end - x, h), color(b.colorKeys.value(k)));
                x = end;
            }
            if (b.openEnd)
                for (int k = 1; k <= 3; ++k)
                    p->fillRect(QRect(x + k * S(3), row.top() + (pitch - h) / 2, S(1), h), color(b.colorKeys.value(b.values.size() - 1)));
            p->setPen(color(keys::colors::GraphText));
            draw::text(p, QRect(right + S(4), row.top(), numberW + S(4), row.height()), Qt::AlignRight, fmt::number(sum));
        }
        if (hits)
            *hits << MapHit{b.id, QRectF(row), b.tip.isEmpty() ? b.label : b.tip};
    }
}

void history(QPainter *p, const QRect &r, const MapHistory &h, const QList<Series> &series)
{
    const QFontMetrics fm(p->font());
    qint64 most = 1;
    int length = 0;
    for (const Series &s : series) {
        const QList<qint64> v = h.values.value(s.name);
        length = qMax(length, int(v.size()));
        for (const qint64 x : v)
            most = qMax(most, s.perMinute > 0 ? qint64(x * s.perMinute) : x);
    }
    most = niceMax(most);
    const int axisW = fm.horizontalAdvance(fmt::number(most)) + S(6);
    const QRect plot(r.left() + axisW, r.top() + S(6), r.width() - axisW - S(6), r.height() - S(8) - fm.height());
    if (plot.width() < S(20) || plot.height() < S(10))
        return;
    for (int i = 0; i <= 2; ++i) {
        const int y = plot.bottom() - i * (plot.height() - 1) / 2;
        p->setPen(QPen(color(keys::colors::ListGrid), uiLine()));
        p->drawLine(plot.left(), y, plot.right(), y);
        p->setPen(color(keys::colors::GraphText));
        draw::text(p, QRect(r.left(), y - fm.height() / 2, axisW - S(4), fm.height()), Qt::AlignRight, fmt::number(most * i / 2));
    }
    const QRect under(plot.left(), plot.bottom() + S(1), plot.width(), fm.height());
    //: a chart of the last hour: its left end
    draw::text(p, under, Qt::AlignLeft, QObject::tr("60 min ago"));
    //: a chart of the last hour: its right end
    draw::text(p, under, Qt::AlignRight, QObject::tr("now"));
    constexpr int kFull = 360;                // one hour in steps of 10 seconds
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    for (const Series &s : series) {
        const QList<qint64> v = h.values.value(s.name);
        p->setPen(QPen(color(s.colorKey), qMax(1, S(1))));
        QPointF last;
        bool have = false;
        for (int i = 0; i < v.size(); ++i) {
            if (v.at(i) < 0) {
                have = false;
                continue;
            }
            const double value = s.perMinute > 0 ? v.at(i) * s.perMinute : double(v.at(i));
            const QPointF at(plot.right() - double(v.size() - 1 - i) / (kFull - 1) * (plot.width() - 1),
                             plot.bottom() - value / most * (plot.height() - 1));
            if (have)
                p->drawLine(last, at);
            last = at;
            have = true;
        }
    }
    p->restore();
}

} // namespace mx::ui::mapdraw

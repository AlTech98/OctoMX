// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] What the maps draw with: dots, labels that keep out of each other's way, bars and lines over the last hour.
// All sizes are device pixels made with S(); all colours are colour settings, so every theme works.
#pragma once

#include <QtCore/QList>
#include <QtCore/QPointF>
#include <QtCore/QRect>
#include <QtCore/QStringList>
#include <QtGui/QColor>

#include "mx/network_map.h"
#include "ui/pages/maps/map_canvas.h"

class QPainter;

namespace mx::ui::mapdraw {

// a state is told by colour and shape (green and red look alike to some people)
// (Dotted: a dotted line, for a legend; a dot drawn with it is Full)
enum class Shape { Full, Ring, Square, SquareRing, Dotted };
// one dot of `size` px around c; returns its area
QRectF dot(QPainter *p, const QPointF &c, double size, const QColor &color, Shape shape = Shape::Full);

// the size of a dot for a number others claim: between minPx and maxPx, logarithmic, never larger however wild the claim
double sizeOf(qint64 value, qint64 most, double minPx, double maxPx);
// an angle (radians) that stays the same while the node is there: from its place (bits `skipBits` on), else from its id
double angleOf(const QByteArray &place, const QString &id, int skipBits = 0);
// how many leading bits of `place` (a distance) are 0: the bits shared with the target
int sharedBits(const QByteArray &place);

// Labels in the order they are given: the most important first. One that would cover another or leave the picture is
// left out (the tool tip has every name).
class Labels {
public:
    Labels(QPainter *p, const QRect &bounds) : m_p(p), m_bounds(bounds) {}
    void block(const QRectF &area) { m_used << area; }         // a dot no label may cover
    bool put(const QRectF &dotArea, const QString &text, const QColor &color);

private:
    QPainter *m_p;
    QRect m_bounds;
    QList<QRectF> m_used;
};

// horizontal bars, one row per entry: the label at the left, the numbers at the right
struct Bar {
    QString label, id, tip;
    QList<qint64> values;         // stacked, or one below the other (sideBySide)
    QStringList colorKeys;        // one per value
    bool openEnd = false;         // there may be more (a limit was reached)
};
void bars(QPainter *p, const QRect &r, const QList<Bar> &rows, bool sideBySide, QList<MapHit> *hits);

// counters over the last hour (MapHistory), the newest at the right; -1 (the network was off) is a gap
struct Series {
    QString name;                 // MapCounter::name
    QString colorKey;
    double perMinute = 0;         // for sums: values are shown per minute (6 with a step of 10 s); 0 = as they are
};
void history(QPainter *p, const QRect &r, const MapHistory &h, const QList<Series> &series);

// a rounded-up end of an axis (1, 2, 5, 10, 20 ...)
qint64 niceMax(qint64 v);

} // namespace mx::ui::mapdraw

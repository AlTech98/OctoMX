// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/pages/maps/map_canvas.h"

#include <QtGui/QContextMenuEvent>
#include <QtGui/QHelpEvent>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>

#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/tips.h"

namespace mx::ui {

MapCanvas::MapCanvas(QWidget *parent) : QFrame(parent)
{
    setFrameStyle(QFrame::StyledPanel | QFrame::Sunken);
    setLineWidth(2 * uiLine());
    setAttribute(Qt::WA_OpaquePaintEvent);
    connect(Colors::instance(), &Colors::changed, this, &MapCanvas::refresh);
    connect(Fonts::instance(), &Fonts::changed, this, &MapCanvas::refresh);
}

QSize MapCanvas::sizeHint() const { return SS(320, 160); }
QSize MapCanvas::minimumSizeHint() const { return SS(80, 40); }

void MapCanvas::setPainter(Painter p)
{
    m_painter = std::move(p);
    refresh();
}

void MapCanvas::setMessage(const QString &text)
{
    if (m_message == text)
        return;
    m_message = text;
    refresh();
}

void MapCanvas::setSelected(const QString &id)
{
    if (m_selected == id)
        return;
    m_selected = id;
    update();
}

void MapCanvas::refresh()
{
    m_stale = true;
    update();
}

void MapCanvas::draw()
{
    const QRect r = contentsRect();
    if (!m_stale && m_picture.size() == r.size())
        return;
    m_stale = false;
    m_hits.clear();
    m_picture = QPixmap(r.size());
    if (r.isEmpty())
        return;
    ++m_draws;
    const QRect all(QPoint(0, 0), r.size());
    QPainter p(&m_picture);
    p.setFont(font());
    p.fillRect(all, color(keys::colors::GraphBackground));
    p.setPen(color(keys::colors::GraphText));
    if (!m_message.isEmpty()) {
        p.drawText(all.adjusted(S(8), S(4), -S(8), -S(4)), Qt::AlignCenter | Qt::TextWordWrap, m_message);
        return;
    }
    if (m_painter)
        m_painter(p, all, m_hits);
}

const QList<MapHit> &MapCanvas::hits()
{
    draw();
    return m_hits;
}

void MapCanvas::paintEvent(QPaintEvent *e)
{
    draw();
    const QRect r = contentsRect();
    QPainter p(this);
    p.drawPixmap(r.topLeft(), m_picture);
    if (!m_selected.isEmpty()) {
        p.setClipRect(r);
        p.setPen(QPen(color(keys::colors::GraphText), uiLine()));
        p.setBrush(Qt::NoBrush);
        for (const MapHit &h : std::as_const(m_hits))
            if (h.id == m_selected)
                p.drawRect(h.area.translated(r.topLeft()).adjusted(-S(2), -S(2), S(2), S(2)));
    }
    p.end();
    QFrame::paintEvent(e);   // the sunken frame
}

int MapCanvas::hitAt(const QPointF &pos)
{
    const QPointF at = pos - contentsRect().topLeft();
    int best = -1;
    double size = 0;
    const QList<MapHit> &l = hits();
    for (int i = 0; i < l.size(); ++i) {
        const QRectF a = l.at(i).area.adjusted(-S(1), -S(1), S(1), S(1));
        if (!a.contains(at))
            continue;
        const double s = a.width() * a.height();
        if (best < 0 || s < size) {
            best = i;
            size = s;
        }
    }
    return best;
}

void MapCanvas::mousePressEvent(QMouseEvent *e)
{
    const int i = hitAt(e->position());
    const QString id = i < 0 ? QString() : m_hits.at(i).id;
    if (e->button() == Qt::LeftButton || (e->button() == Qt::RightButton && !id.isEmpty()))
        emit picked(id);
}

void MapCanvas::mouseDoubleClickEvent(QMouseEvent *e)
{
    const int i = hitAt(e->position());
    if (e->button() == Qt::LeftButton && i >= 0 && !m_hits.at(i).id.isEmpty())
        emit activated(m_hits.at(i).id);
}

void MapCanvas::contextMenuEvent(QContextMenuEvent *e)
{
    const int i = hitAt(e->pos());
    emit menuAt(i < 0 ? QString() : m_hits.at(i).id, e->globalPos());
}

bool MapCanvas::event(QEvent *e)
{
    if (e->type() == QEvent::ToolTip) {
        auto *h = static_cast<QHelpEvent *>(e);
        const int i = hitAt(h->pos());
        if (i < 0)
            tips::show(h->globalPos(), QString(), this);
        else
            tips::show(h->globalPos(), m_hits.at(i).tip, this, m_hits.at(i).area.toAlignedRect().translated(contentsRect().topLeft()));
        return true;
    }
    return QFrame::event(e);
}

} // namespace mx::ui

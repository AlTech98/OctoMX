// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/pages/maps/map_pane.h"

#include <QtGui/QPainter>

#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/format.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"

namespace mx::ui {

MapPane::MapPane(const QString &caption, QWidget *content, QWidget *parent) : QWidget(parent), m_caption(caption), m_content(content)
{
    m_content->setParent(this);
    connect(Colors::instance(), &Colors::changed, this, qOverload<>(&QWidget::update));
    connect(Fonts::instance(), &Fonts::changed, this, [this] { place(); update(); });
    setMinimumSize(SS(100, 60));
}

void MapPane::setCaption(const QString &text)
{
    if (m_caption == text)
        return;
    m_caption = text;
    place();
    update();
}

void MapPane::setLegend(const QList<LegendEntry> &legend)
{
    m_legend = legend;
    place();
    update();
}

int MapPane::legendWidth() const
{
    int w = 0;
    for (const LegendEntry &e : m_legend)
        w += S(14 + 4 + 10) + fontMetrics().horizontalAdvance(e.text);
    return w;
}

bool MapPane::legendFits() const { return legendWidth() <= width() - S(4); }

int MapPane::headHeight() const
{
    const bool two = !m_legend.isEmpty() && fontMetrics().horizontalAdvance(m_caption) + S(16) + legendWidth() > width() - S(4);
    return two ? S(32) : S(17);
}

void MapPane::place()
{
    const int h = headHeight();
    m_content->setGeometry(0, h, width(), qMax(0, height() - h));
}

void MapPane::resizeEvent(QResizeEvent *) { place(); }

void MapPane::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const QFontMetrics fm(font());
    const bool two = headHeight() > S(17);
    p.setPen(chrome::Text);
    draw::text(&p, QRect(S(2), 0, width() - S(4), S(16)), Qt::AlignLeft, fmt::elide(m_caption, fm, width() - S(4)));
    int x = two ? S(2) : width() - S(2) - legendWidth() + S(10);
    const int y = two ? S(16) : 0;
    for (const LegendEntry &e : m_legend) {
        const int tw = fm.horizontalAdvance(e.text);
        const bool line = e.shape == mapdraw::Shape::Square;
        if (line) {
            const QRect sw(x, y + S(4), S(14), S(8));
            p.fillRect(sw, color(e.colorKey));
            draw::edge(&p, sw, chrome::Text, chrome::Text);
        } else {
            // on the black of the picture, so the shape is seen as it is there
            const QRect sw(x, y + S(2), S(14), S(12));
            p.fillRect(sw, color(keys::colors::GraphBackground));
            if (e.shape == mapdraw::Shape::Dotted) {
                p.setPen(QPen(color(e.colorKey), uiLine(), Qt::DotLine));
                p.drawLine(sw.left() + S(1), sw.center().y(), sw.right() - S(1), sw.center().y());
            } else {
                mapdraw::dot(&p, QRectF(sw).center(), S(8), color(e.colorKey), e.shape);
            }
        }
        p.setPen(chrome::Text);
        draw::text(&p, QRect(x + S(18), y, tw + S(2), S(16)), Qt::AlignLeft, e.text);
        x += S(14 + 4 + 10) + tw;
    }
}

} // namespace mx::ui

// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] One pane of a network's map: a caption with its legend above a canvas or a list. The legend goes to a second
// line when both do not fit one.
#pragma once

#include <QtCore/QList>
#include <QtWidgets/QWidget>

#include "ui/pages/maps/map_draw.h"

namespace mx::ui {

struct LegendEntry {
    QString colorKey;
    QString text;
    mapdraw::Shape shape = mapdraw::Shape::Square;
};

class MapPane : public QWidget {
    Q_OBJECT
public:
    // takes the content (a MapCanvas, an MxListView, a splitter ...)
    MapPane(const QString &caption, QWidget *content, QWidget *parent = nullptr);
    void setCaption(const QString &text);
    QString caption() const { return m_caption; }
    void setLegend(const QList<LegendEntry> &legend);
    const QList<LegendEntry> &legend() const { return m_legend; }
    QWidget *content() const { return m_content; }
    int headHeight() const;      // one or two lines
    // the words of the legend that are cut at this width (tests and the fit check)
    bool legendFits() const;

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;

private:
    void place();
    int legendWidth() const;
    QString m_caption;
    QList<LegendEntry> m_legend;
    QWidget *m_content;
};

} // namespace mx::ui

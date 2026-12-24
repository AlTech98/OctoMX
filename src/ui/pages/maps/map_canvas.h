// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] A pane of a network's map that is drawn by a function and knows what is where.
//
// The painter draws the whole picture and names the areas of what it drew (MapHit). The canvas keeps the picture: it is
// drawn again after refresh(), a new size, theme or font, never because the mouse moves. The selected node gets a ring on
// top. Nothing moves by itself: a node's place comes from its id or place, never from its row number.
#pragma once

#include <QtCore/QList>
#include <QtCore/QString>
#include <QtGui/QPixmap>
#include <QtWidgets/QFrame>

#include <functional>

class QPainter;

namespace mx::ui {

struct MapHit {
    QString id;                  // the node (empty: only a tool tip)
    QRectF  area;
    QString tip;
};

class MapCanvas : public QFrame {
    Q_OBJECT
public:
    using Painter = std::function<void(QPainter &p, const QRect &r, QList<MapHit> &hits)>;
    explicit MapCanvas(QWidget *parent = nullptr);
    void setPainter(Painter p);
    // shown in the middle instead of the picture ("Search for something: the map shows who answers."); empty = the picture
    void setMessage(const QString &text);
    QString message() const { return m_message; }
    void setSelected(const QString &id);
    QString selected() const { return m_selected; }
    void refresh();                          // the data changed
    const QList<MapHit> &hits();             // draws first when needed (tests)
    int draws() const { return m_draws; }    // how often the picture was drawn (tests)
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void picked(const QString &id);          // a click on a node; empty: beside all of them
    void activated(const QString &id);       // a double click
    void menuAt(const QString &id, const QPoint &globalPos);

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    bool event(QEvent *e) override;

private:
    void draw();
    int hitAt(const QPointF &pos);           // the smallest area under the mouse, -1 = none
    Painter m_painter;
    QString m_message, m_selected;
    QPixmap m_picture;
    QList<MapHit> m_hits;
    bool m_stale = true;
    int m_draws = 0;
};

} // namespace mx::ui

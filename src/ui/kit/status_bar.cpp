// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/status_bar.h"

#include <QtGui/QHelpEvent>
#include <QtGui/QPainter>
#include <QtWidgets/QSizeGrip>

#include "ui/kit/colors.h"
#include "ui/kit/draw.h"
#include "ui/kit/fit_layout.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/tips.h"

namespace mx::ui {

using namespace chrome;

namespace {
// [lang-2a] a translation of Float / Dock longer than the tab: the tab grows to the left (English: 38 px)
void fitTab(FloatTab *tab)
{
    if (!fit::autoFit())
        return;
    const int right = tab->geometry().right();
    tab->setFixedSize(qMax(S(38), QFontMetrics(normalFont()).horizontalAdvance(tab->text()) + S(12)), S(12));
    tab->move(right + 1 - tab->width(), tab->y());
}
} // namespace

FloatTab::FloatTab(QWidget *parent) : QWidget(parent), m_text(tr("Float"))
{
    setObjectName(QStringLiteral("floatTab"));
    // [ui-g]
    setToolTip(tr("Float: show this page in a window of its own, to see it beside another page. "
                  "Dock (or closing the window) puts it back."));
    setFixedSize(SS(38, 12));
    setCursor(Qt::ArrowCursor);
    fitTab(this);
}

void FloatTab::setText(const QString &t)
{
    m_text = t;
    fitTab(this);
    update();
}

void FloatTab::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), Face);
    const int h = height();
    const int t = uiLine();
    if (draw::flat()) {   // [theme-1] flat: an outlined tab, round at the bottom
        draw::panel(&p, rect().adjusted(0, -S(6), 0, 0), Button, Border, draw::radius(), draw::borderWidth());
        p.setPen(Text);
        p.setFont(normalFont());
        p.drawText(QRect(0, -S(2), width(), h + S(1)), Qt::AlignHCenter | Qt::AlignVCenter, m_text);
        return;
    }
    // upside-down sheet tab: white slanted left edge, gray slanted right edge and bottom
    for (int y = 0; y < h; ++y) {
        const int inset = y * S(4) / (h - 1);   // 0..4
        p.fillRect(QRect(inset, y, t, 1), Light);
        p.fillRect(QRect(width() - t - inset, y, t, 1), Shadow);
    }
    p.fillRect(QRect(S(4), h - t, width() - 2 * S(4), t), Shadow);
    p.setPen(Text);
    p.setFont(normalFont());
    p.drawText(QRect(0, -S(2), width(), h + S(1)), Qt::AlignHCenter | Qt::AlignVCenter, m_text);
}

void FloatTab::mousePressEvent(QMouseEvent *)
{
    emit clicked();
}

StatusBar::StatusBar(QWidget *parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("statusBar"));
    setFixedHeight(S(20));
    m_float = new FloatTab(this);
    m_grip = new QSizeGrip(this);
    m_grip->setFixedSize(SS(13, 13));
}

void StatusBar::setFields(const QStringList &fields, const QStringList &tips)
{
    m_fieldTips = tips;
    if (m_fields == fields)
        return;
    m_fields = fields;
    update();
}

QString StatusBar::fieldTipAt(const QPoint &pos) const
{
    const QFontMetrics fm(normalFont());
    int x = S(5);
    const int limit = m_float->x() - S(4);
    for (int i = 0; i < m_fields.size() && x < limit; ++i) {
        const int w = fm.horizontalAdvance(m_fields.at(i));
        if (pos.x() >= x && pos.x() < qMin(limit, x + w + S(11)))
            return m_fieldTips.value(i);
        x += w + S(11);
    }
    return QString();
}

void StatusBar::setSummary(const QStringList &variants, const QString &toolTip)
{
    m_summaryTip = toolTip;
    if (m_summary == variants)
        return;
    m_summary = variants;
    update();
}

QString StatusBar::shownSummary() const
{
    QString text;
    summaryRect(&text);
    return text;
}

QRect StatusBar::summaryRect(QString *text) const
{
    const QFontMetrics fm(normalFont());
    int x = S(5);
    for (const QString &f : m_fields)
        x += fm.horizontalAdvance(f) + S(11);
    const int right = m_float->x() - S(12);
    for (const QString &t : m_summary) {
        const int w = fm.horizontalAdvance(t) + S(2);
        if (x + S(16) + w > right)
            continue;
        *text = t;
        return QRect(right - w, 0, w, height());
    }
    return {};
}

bool StatusBar::event(QEvent *e)
{
    if (e->type() == QEvent::ToolTip) {
        auto *h = static_cast<QHelpEvent *>(e);
        QString text;
        const QRect r = summaryRect(&text);
        if (r.contains(h->pos()) && !m_summaryTip.isEmpty()) {
            tips::show(h->globalPos(), m_summaryTip, this, r);
            return true;
        }
        const QString tip = fieldTipAt(h->pos());   // [iss-2]
        if (!tip.isEmpty()) {
            tips::show(h->globalPos(), tip, this);
            return true;
        }
    }
    return QWidget::event(e);
}

void StatusBar::setSizeGripVisible(bool v)
{
    m_grip->setVisible(v);
}

void StatusBar::resizeEvent(QResizeEvent *)
{
    m_grip->move(width() - m_grip->width(), height() - m_grip->height());
    m_float->move(width() - S(26) - m_float->width(), S(1));
}

void StatusBar::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), Face);
    p.setPen(Text);
    p.setFont(normalFont());
    const QFontMetrics fm(normalFont());
    int x = S(5);
    const int limit = m_float->x() - S(4);
    for (const QString &f : std::as_const(m_fields)) {
        if (x >= limit)
            break;
        const int w = fm.horizontalAdvance(f);
        p.save();
        p.setClipRect(QRect(x, 0, qMax(0, limit - x), height()));
        draw::text(&p, QRect(x, 0, w + S(2), height()), Qt::AlignLeft, f);
        p.restore();
        x += w + S(11);
    }
    QString text;   // [ui-l]
    const QRect r = summaryRect(&text);
    if (!text.isEmpty())
        draw::text(&p, r, Qt::AlignLeft, text);
}

} // namespace mx::ui

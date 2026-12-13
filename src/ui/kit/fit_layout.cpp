// SPDX-License-Identifier: GPL-3.0-or-later
// [lang-1] make room for translated texts (see fit_layout.h)
#include "ui/kit/fit_layout.h"
#include "ui/kit/plain_text.h"

#include <algorithm>

#include <QtCore/QCoreApplication>
#include <QtCore/QEvent>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtGui/QScreen>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QAbstractSpinBox>
#include <QtWidgets/QAbstractScrollArea>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLayout>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMainWindow>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QRadioButton>
#include <QtWidgets/QSplitter>
#include <QtWidgets/QStackedWidget>

#include "ui/kit/fit_check.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"

namespace mx::ui::fit {

namespace {

bool g_on = false;

bool inLayout(const QLayout *l, const QWidget *w)
{
    if (!l)
        return false;
    for (int i = 0; i < l->count(); ++i) {
        QLayoutItem *it = l->itemAt(i);
        if (it->widget() == w)
            return true;
        if (it->layout() && inLayout(it->layout(), w))
            return true;
    }
    return false;
}

// placed by a layout (or by a container that places its children itself)
bool managed(const QWidget *w)
{
    const QWidget *p = w->parentWidget();
    if (!p)
        return true;
    if (qobject_cast<const QSplitter *>(p) || qobject_cast<const QStackedWidget *>(p))
        return true;
    return inLayout(p->layout(), w);
}

// the window and the pages of its stacks and tabs that are not on top now (fitted as well)
QList<QWidget *> rootsOf(QWidget *top)
{
    QList<QWidget *> out{top};
    for (QStackedWidget *s : top->findChildren<QStackedWidget *>())
        for (int i = 0; i < s->count(); ++i)
            if (QWidget *page = s->widget(i); page && page != s->currentWidget() && !out.contains(page))
                out << page;
    return out;
}

QList<Finding> cuts(QWidget *top)
{
    QList<Finding> out;
    QSet<QPair<QWidget *, QString>> seen;
    for (QWidget *r : rootsOf(top))
        for (const Finding &f : check(r, false))
            if (f.kind == Kind::Cut && f.widget && !seen.contains({f.widget, f.text})) {
                seen.insert({f.widget, f.text});
                out << f;
            }
    return out;
}

// every control keeps its place in proportion to a width that grew by f
void stretchChildren(QWidget *w, double f)
{
    if (qobject_cast<QAbstractScrollArea *>(w))
        return;   // a list or a scrolled page places its contents itself
    for (QObject *o : w->children()) {
        auto *c = qobject_cast<QWidget *>(o);
        if (!c || c->isWindow())
            continue;
        if (managed(c)) {
            // the page of a stack takes the stack's new width: its own controls are placed by hand
            if (qobject_cast<QStackedWidget *>(w))
                stretchChildren(c, f);
            continue;
        }
        const QRect g = c->geometry();
        const int x1 = qRound(g.x() * f), x2 = qRound((g.x() + g.width()) * f);
        if (c->minimumWidth() == c->maximumWidth())
            c->setFixedWidth(x2 - x1);
        c->setGeometry(x1, g.y(), x2 - x1, g.height());
        stretchChildren(c, f);
    }
}

bool verticalCut(const Finding &f)
{
    if (qobject_cast<WrapLabel *>(f.widget))
        return true;
    if (auto *s = qobject_cast<StaticText *>(f.widget))
        return s->wrapping();
    if (auto *l = qobject_cast<QLabel *>(f.widget))
        return l->wordWrap();
    return false;
}

struct Room {
    int left, right, bottom;
};

// the free room around w in its parent: up to the next visible control on each side
Room roomOf(QWidget *w)
{
    QWidget *p = w->parentWidget();
    const QRect g = w->geometry();
    const QRect inner = p->contentsRect();
    Room r{inner.left() + S(2), inner.right() + 1 - S(2), inner.bottom() + 1 - S(2)};
    if (qobject_cast<QGroupBox *>(p))
        r.right = p->width() - S(6);
    for (QObject *o : p->children()) {
        auto *s = qobject_cast<QWidget *>(o);
        if (!s || s == w || s->isWindow() || s->isHidden())
            continue;
        const QRect sg = s->geometry();
        if (sg.contains(g) || sg.width() <= 0 || sg.height() <= 0)
            continue;   // a frame drawn around it
        const bool sameRow = sg.top() < g.bottom() && sg.bottom() > g.top();
        if (sameRow) {
            if (sg.left() >= g.right())
                r.right = qMin(r.right, sg.left() - S(3));
            else if (sg.right() <= g.left())
                r.left = qMax(r.left, sg.right() + 1 + S(3));
        }
        const bool sameColumn = sg.left() < g.right() && sg.right() > g.left();
        if (sameColumn && sg.top() >= g.bottom())
            r.bottom = qMin(r.bottom, sg.top() - S(1));
    }
    return r;
}

void setWidthAt(QWidget *w, int x, int width)
{
    if (w->minimumWidth() == w->maximumWidth())
        w->setFixedWidth(width);
    w->setGeometry(x, w->y(), width, w->height());
}

void setHeightTo(QWidget *w, int height)
{
    if (w->minimumHeight() == w->maximumHeight())
        w->setFixedHeight(height);
    w->resize(w->width(), height);
}

// [mac-fit] a field a label names: an edit, a drop-down list, a spin box
bool isField(const QWidget *w)
{
    return qobject_cast<const QLineEdit *>(w) || qobject_cast<const QComboBox *>(w) || qobject_cast<const QAbstractSpinBox *>(w);
}

// [mac-fit] a label (or a check box) still too narrow with a field right beside it ("Save in: [folder]",
// "[x] Limit to [ 50 ]"): the field gives the
// rest from its left side, and so does every field that starts where it starts (a column of fields stays a
// column); each keeps at least two thirds of its width. Returns the pixels the label got.
int takeFromField(QWidget *w, int missing)
{
    QWidget *p = w->parentWidget();
    const QRect g = w->geometry();
    QWidget *next = nullptr;
    for (QObject *o : p->children()) {
        auto *s = qobject_cast<QWidget *>(o);
        if (!s || s == w || s->isWindow() || s->isHidden())
            continue;
        const QRect sg = s->geometry();
        if (sg.top() < g.bottom() && sg.bottom() > g.top() && sg.left() >= g.right() && (!next || sg.left() < next->x()))
            next = s;
    }
    if (!next || !isField(next) || managed(next))
        return 0;
    QList<QWidget *> column;
    for (QObject *o : p->children())
        if (auto *s = qobject_cast<QWidget *>(o); s && !s->isWindow() && !s->isHidden() && isField(s) && !managed(s) &&
                                                   qAbs(s->x() - next->x()) <= S(1))
            column << s;
    int give = missing;
    for (QWidget *c : std::as_const(column))
        give = qMin(give, c->width() / 3);
    if (give <= 0)
        return 0;
    for (QWidget *c : std::as_const(column))
        setWidthAt(c, c->x() + give, c->width() - give);
    setWidthAt(w, w->x(), w->width() + give);
    return give;
}

void makeRoom(const Finding &f)
{
    QWidget *w = f.widget;
    if (!w || !w->parentWidget())
        return;
    if (managed(w)) {
        // a layout gives a control at least its minimum: ask for the width the text needs
        if (!verticalCut(f) && !qobject_cast<QAbstractScrollArea *>(w))
            w->setMinimumWidth(qMin(w->width() + f.need - f.have + S(2), w->width() * 2));
        return;
    }
    const Room room = roomOf(w);
    const QRect g = w->geometry();
    if (verticalCut(f)) {
        // more lines than the height holds: take the free room below, then the room to the right
        const int want = g.height() + f.need - f.have;
        setHeightTo(w, qMin(want, qMax(g.height(), room.bottom - g.y())));
        if (w->height() < want && room.right > g.x() + g.width())
            setWidthAt(w, g.x(), room.right - g.x());
        if (auto *s = qobject_cast<StaticText *>(w); s && s->wrappedRect().height() > s->height())
            setHeightTo(w, qMin(s->wrappedRect().height(), qMax(s->height(), room.bottom - g.y())));
        return;
    }
    const int extra = f.need - f.have + S(2);
    int align = Qt::AlignLeft;
    if (auto *s = qobject_cast<StaticText *>(w))
        align = s->alignment();
    else if (auto *l = qobject_cast<QLabel *>(w))
        align = int(l->alignment());
    const bool button = qobject_cast<QPushButton *>(w) != nullptr;
    const int roomR = qMax(0, room.right - (g.x() + g.width()));
    const int roomL = qMax(0, g.x() - room.left);
    int dl = 0, dr = 0;
    if (align & Qt::AlignRight) {
        dl = qMin(extra, roomL);
        dr = qMin(extra - dl, roomR);
    } else if (button || (align & Qt::AlignHCenter)) {
        dl = qMin(extra / 2, roomL);
        dr = qMin(extra - dl, roomR);
        dl = qMin(extra - dr, roomL);
    } else {
        dr = qMin(extra, roomR);   // check boxes and left-aligned texts keep their left edge (columns)
    }
    if (dl || dr)
        setWidthAt(w, g.x() - dl, g.width() + dl + dr);
    if (dl + dr >= extra)
        return;
    if (!(align & (Qt::AlignRight | Qt::AlignHCenter)) &&
        (qobject_cast<StaticText *>(w) || qobject_cast<QLabel *>(w) || qobject_cast<QCheckBox *>(w) || qobject_cast<QRadioButton *>(w)) &&
        dl + dr + takeFromField(w, extra - dl - dr) >= extra)
        return;
    // a static text that still does not fit wraps onto the free lines below it
    if (auto *s = qobject_cast<StaticText *>(w)) {
        s->setWrapping(true);
        const int h = s->wrappedRect().height();
        if (h > s->height() && g.y() + h <= room.bottom)
            setHeightTo(s, h);
        else if (h > s->height())
            s->setWrapping(false);
    } else if (auto *l = qobject_cast<QLabel *>(w); l && l->pixmap().isNull() && !showsRichText(l)) {
        const int h = QFontMetrics(l->font()).boundingRect(l->rect(), Qt::TextWordWrap, l->text()).height();
        if (h > l->height() && g.y() + h <= room.bottom) {
            l->setWordWrap(true);
            setHeightTo(l, h);
        }
    }
}

class Fitter : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (e->type() == QEvent::Show && o->isWidgetType()) {
            auto *w = static_cast<QWidget *>(o);
            if (w->isWindow() && !qobject_cast<QMenu *>(w) && !w->property("mxFitDone").toBool() &&
                w->windowType() != Qt::ToolTip && w->windowType() != Qt::Popup) {
                w->setProperty("mxFitDone", true);
                fitWindow(w);
            }
        }
        return false;
    }
};

QPointer<Fitter> g_fitter;

} // namespace

void setAutoFit(bool on)
{
    if (qEnvironmentVariableIntValue("MX_NO_FIT"))
        on = false;
    g_on = on;
    if (on && !g_fitter && qApp) {
        g_fitter = new Fitter(qApp);
        qApp->installEventFilter(g_fitter);
    } else if (!on && g_fitter) {
        qApp->removeEventFilter(g_fitter);
        delete g_fitter;
    }
}

bool autoFit()
{
    return g_on;
}

QList<int> shareRow(const QList<int> &needs, int each)
{
    const int n = int(needs.size());
    QList<int> out(n, each);
    bool cut = false;
    qint64 sum = 0;
    for (const int need : needs) {
        cut = cut || need > each;
        sum += qMax(0, need);
    }
    if (!cut || n == 0)
        return out;   // the classic row
    const qint64 total = qint64(each) * n;
    QList<bool> fixed(n, false);
    qint64 left = total;
    int open = n;
    if (sum <= total) {
        // the buttons that need more than an even share of what is left get their need, until none does
        for (bool again = true; again && open;) {
            again = false;
            const qint64 share = left / open;
            for (int i = 0; i < n; ++i)
                if (!fixed.at(i) && needs.at(i) > share) {
                    fixed[i] = true;
                    out[i] = needs.at(i);
                    left -= needs.at(i);
                    --open;
                    again = true;
                }
        }
    } else {
        // too long together: the short texts keep their room (shortest first), the long ones share the rest
        QList<int> order(n);
        for (int i = 0; i < n; ++i)
            order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return needs.at(a) < needs.at(b); });
        for (const int i : std::as_const(order)) {
            if (qint64(qMax(0, needs.at(i))) * open > left)
                break;
            fixed[i] = true;
            out[i] = qMax(0, needs.at(i));
            left -= out.at(i);
            --open;
        }
    }
    // the others share what is left evenly (the odd pixels to the first ones): the row keeps its length
    if (open) {
        const qint64 share = left / open;
        qint64 extra = left - share * open;
        for (int i = 0; i < n; ++i)
            if (!fixed.at(i)) {
                out[i] = int(share) + (extra > 0 ? 1 : 0);
                --extra;
            }
    }
    return out;
}

int fitWindow(QWidget *top)
{
    if (!top)
        return 0;
    QList<Finding> cs = cuts(top);
    if (cs.isEmpty())
        return 0;
    // 1. a window of fixed size grows wider by the factor its texts need
    const bool fixedWidth = top->minimumWidth() == top->maximumWidth();
    if (!qobject_cast<QMainWindow *>(top) && (fixedWidth || (qobject_cast<QDialog *>(top) && !top->layout()))) {
        double f = 1.0;
        for (const Finding &c : cs)
            if (c.have > 0 && !verticalCut(c) && !qobject_cast<QComboBox *>(c.widget))
                f = qMax(f, double(c.need + S(3)) / c.have);
        f = qMin(f, kMaxStretch);
        if (const QScreen *sc = top->screen())
            f = qMin(f, sc->availableGeometry().width() * 0.95 / qMax(1, top->width()));
        const int oldW = top->width();
        const int newW = qRound(oldW * f);
        if (newW > oldW + S(2)) {
            const double ff = double(newW) / oldW;
            stretchChildren(top, ff);
            if (fixedWidth)
                top->setFixedWidth(newW);
            else
                top->resize(newW, top->height());
            if (top->isVisible() || top->testAttribute(Qt::WA_Moved))
                top->move(top->x() - (newW - oldW) / 2, top->y());
            cs = cuts(top);
        }
    }
    // 2. and 3. the room beside and below each control that is still cut
    for (const Finding &c : cs)
        makeRoom(c);
    return int(cuts(top).size());
}

} // namespace mx::ui::fit

// SPDX-License-Identifier: GPL-3.0-or-later
// [freeze-611] see quit_guard.h
#include "ui/kit/quit_guard.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QPointer>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtWidgets/QApplication>
#include <QtWidgets/QDialog>
#include <QtWidgets/QSystemTrayIcon>
#include <QtWidgets/QToolTip>
#include <QtWidgets/QWidget>

#include <memory>

namespace mx::ui::quit {

namespace {

bool g_begun = false;

bool allowed(const QWidget *w) { return w->objectName() == QLatin1String("closingWindow"); }

void closeLater(QWidget *w)
{
    QPointer<QWidget> p(w);
    QMetaObject::invokeMethod(
        w,
        [p] {
            if (!p || allowed(p)) return;
            if (auto *d = qobject_cast<QDialog *>(p.data()))
                d->reject();   // a dialog in its own loop: the loop ends
            else
                p->close();
        },
        Qt::QueuedConnection);
}

// what shows after begin(): closed again at once (a popup grabs as it shows, the close frees it)
class ShowFilter : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (e->type() == QEvent::Show && o->isWidgetType()) {
            auto *w = static_cast<QWidget *>(o);
            if (w->isWindow() && !allowed(w)) {
                const Qt::WindowType t = w->windowType();
                if (t == Qt::Popup || t == Qt::ToolTip) {
                    w->hide();   // at once: the grab of a popup ends with it
                    closeLater(w);
                } else if (t == Qt::Dialog || t == Qt::Window || t == Qt::Sheet || t == Qt::Tool) {
                    closeLater(w);
                }
            }
        }
        return false;
    }
};

} // namespace

void begin()
{
    if (g_begun) return;
    g_begun = true;
    if (!qApp) return;
    QToolTip::hideText();
    // the popups first: each one holds the pointer and the keyboard (the innermost is the active one)
    for (int guard = 0; guard < 32; ++guard) {
        QWidget *p = QApplication::activePopupWidget();
        if (!p) break;
        p->close();
        if (QApplication::activePopupWidget() == p) p->hide();
    }
    // dialogs that run their own loop (exec): rejected, their loops end once control is back in them
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (!w->isVisible() || allowed(w)) continue;
        if (auto *d = qobject_cast<QDialog *>(w)) d->reject();
    }
    for (QWidget *w : QApplication::topLevelWidgets())
        for (QSystemTrayIcon *icon : w->findChildren<QSystemTrayIcon *>())
            icon->hide();
    qApp->installEventFilter(new ShowFilter(qApp));
}

bool begun() { return g_begun; }

void afterNestedLoops(QObject *context, std::function<void()> step, int maxWaitMs)
{
    // one small object per step: it looks every 20 ms whether the program is back in its main loop
    auto *helper = new QObject(context);
    auto *timer = new QTimer(helper);
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    QObject::connect(timer, &QTimer::timeout, helper, [helper, timer, clock, step = std::move(step), maxWaitMs] {
        // 1 = the main loop (QApplication::exec); more = a dialog, a menu or another loop of its own
        if (QThread::currentThread()->loopLevel() > 1 && clock->elapsed() < maxWaitMs) {
            timer->start(20);
            return;
        }
        const std::function<void()> run = step;   // the step may run a loop of its own: nothing of this closure is used after
        timer->stop();
        helper->deleteLater();
        run();
    });
    timer->setSingleShot(true);
    timer->start(0);
}

void resetForTest()
{
    g_begun = false;
    if (!qApp) return;
    for (QObject *o : qApp->children())
        if (dynamic_cast<ShowFilter *>(o)) {
            qApp->removeEventFilter(o);
            delete o;
        }
}

} // namespace mx::ui::quit

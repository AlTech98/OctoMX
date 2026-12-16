// SPDX-License-Identifier: GPL-3.0-or-later
// Helpers shared by the ui-b tests (tst_uib_*): a frozen mock core + main window in a temporary
// profile, restartable with the same profile to check persistence.
#pragma once

#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtCore/QElapsedTimer>
#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QMenu>

#include "mock/mock_core.h"
#include "mx/services.h"
#include "ui/kit/colors.h"
#include "ui/kit/theme.h"
#include "ui/main_window.h"

namespace uib {

struct App {
    mx::Core *core = nullptr;
    mx::ui::MainWindow *mw = nullptr;

    void start(const QString &profile, bool frozen = true)
    {
        mx::MockOptions o;
        o.frozen = frozen;
        core = mx::createMockCoreWithOptions(profile, o);
        mx::ui::Colors::instance()->attach(core->settings());
        core->start();
        mw = new mx::ui::MainWindow(core);
        mw->resize(1024, 689);
        mw->show();
        QVERIFY(QTest::qWaitForWindowExposed(mw));
        QTest::qWait(30);
    }
    void stop()
    {
        if (mw) {
            mw->saveState();
            delete mw;
            mw = nullptr;
        }
        if (core) {
            core->settings()->sync();
            delete core;
            core = nullptr;
        }
        mx::ui::Colors::instance()->attach(nullptr);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
};

// the currently open popup menu (menus are created with WA_DeleteOnClose)
inline QMenu *openMenu()
{
    for (QWidget *w : QApplication::topLevelWidgets())
        if (auto *m = qobject_cast<QMenu *>(w); m && m->isVisible())
            return m;
    return nullptr;
}

// [win-604] a context menu waited for, not a fixed time: armMenu() before the call that opens it, waitMenu() after. Every
// Show and Hide of a QMenu is counted (an event filter on the application), so a menu that opened and was closed again by
// something else is told apart from one that never opened. Prints how long it took; nullptr after timeoutMs
struct MenuWatch : QObject {
    QElapsedTimer clock;
    int shows = 0, hides = 0;
    qint64 armedAt = 0, lastShow = -1, lastHide = -1;
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (qobject_cast<QMenu *>(o)) {
            if (e->type() == QEvent::Show) {
                ++shows;
                lastShow = clock.elapsed();
            } else if (e->type() == QEvent::Hide) {
                ++hides;
                lastHide = clock.elapsed();
            }
        }
        return false;
    }
    static MenuWatch &get()
    {
        static MenuWatch *w = [] {
            auto *m = new MenuWatch;
            m->clock.start();
            qApp->installEventFilter(m);
            return m;
        }();
        return *w;
    }
};
inline void armMenu()
{
    MenuWatch &w = MenuWatch::get();
    w.shows = w.hides = 0;
    w.lastShow = w.lastHide = -1;
    w.armedAt = w.clock.elapsed();
}
inline QMenu *waitMenu(const char *where, int timeoutMs = 5000)
{
    MenuWatch &w = MenuWatch::get();
    QMenu *m = openMenu();
    while (!m && w.clock.elapsed() - w.armedAt < timeoutMs) {
        QTest::qWait(1);
        m = openMenu();
    }
    const qint64 ms = w.clock.elapsed() - w.armedAt;
    if (m)
        qInfo("[menu] %s: open after %lld ms (shown %lld ms after the call; shows %d, hides %d)", where, ms,
              w.lastShow < 0 ? -1LL : w.lastShow - w.armedAt, w.shows, w.hides);
    else
        qWarning("[menu] %s: NEVER OPEN in %d ms (shows %d, hides %d, last show %lld ms, last hide %lld ms after the call)", where,
                 timeoutMs, w.shows, w.hides, w.lastShow < 0 ? -1LL : w.lastShow - w.armedAt, w.lastHide < 0 ? -1LL : w.lastHide - w.armedAt);
    return m;
}

// [win-604] what is there when a menu or its entry is missing: the ms since armMenu(), the Show and Hide counts, the
// active popup, every visible menu with its entries, the active window and focus, the list's selection
inline void menuDiag(const char *where, QAbstractItemView *list = nullptr)
{
    MenuWatch &w = MenuWatch::get();
    QStringList menus;
    for (QWidget *t : QApplication::topLevelWidgets())
        if (auto *m = qobject_cast<QMenu *>(t)) {
            QStringList acts;
            for (QAction *a : m->actions())
                acts << a->text().remove(QLatin1Char('&'));
            menus << QStringLiteral("%1(%2 visible=%3: %4)").arg(QString::fromLatin1(m->metaObject()->className()), m->objectName())
                         .arg(m->isVisible()).arg(acts.join(QLatin1Char('|')));
        }
    QWidget *pop = QApplication::activePopupWidget(), *act = QApplication::activeWindow(), *foc = QApplication::focusWidget();
    QString sel;
    if (list && list->selectionModel())
        sel = QStringLiteral("selected rows %1, current row %2").arg(list->selectionModel()->selectedRows().size()).arg(list->currentIndex().row());
    qWarning("[menu-diag] %s: %lld ms since the call; shows %d, hides %d (last show %lld, last hide %lld ms after the call); "
             "active popup %s; active window %s; focus %s; app state %d; %s; menus: %s",
             where, w.clock.elapsed() - w.armedAt, w.shows, w.hides, w.lastShow < 0 ? -1LL : w.lastShow - w.armedAt,
             w.lastHide < 0 ? -1LL : w.lastHide - w.armedAt,
             pop ? qPrintable(QString::fromLatin1(pop->metaObject()->className()) + QLatin1Char('/') + pop->objectName()) : "none",
             act ? qPrintable(act->objectName()) : "none", foc ? qPrintable(foc->objectName()) : "none", int(QGuiApplication::applicationState()),
             qPrintable(sel), menus.isEmpty() ? "none" : qPrintable(menus.join(QStringLiteral("; "))));
}

inline QAction *menuAction(QMenu *m, const QString &text)
{
    if (!m)
        return nullptr;
    for (QAction *a : m->actions())
        if (a->text().remove(QLatin1Char('&')) == text)
            return a;
    return nullptr;
}

inline void closeMenus()
{
    for (QWidget *w : QApplication::topLevelWidgets())
        if (auto *m = qobject_cast<QMenu *>(w); m && m->isVisible())
            m->close();
    QTest::qWait(10);
}

inline int visibleTopLevels(const QWidget *except = nullptr)
{
    int n = 0;
    for (QWidget *w : QApplication::topLevelWidgets())
        if (w != except && w->isVisible() && !qobject_cast<QMenu *>(w))
            ++n;
    return n;
}

inline mx::UserRef user(const QString &name, mx::Net n = mx::Net::Overlay)
{
    mx::UserRef u;
    u.net = n;
    u.id = name;
    u.name = name;
    return u;
}

} // namespace uib

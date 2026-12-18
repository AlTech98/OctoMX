// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-612] see exist_ask.h
#include "ui/exist_ask.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QEvent>
#include <QtCore/QFileInfo>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtGui/QGuiApplication>

#include <atomic>

#include "mx/services.h"
#include "ui/dialogs/exist_dialogs.h"
#include "ui/main_window.h"
#include "ui/os_integration.h"
#include "ui/tray.h"

namespace mx::ui {

// ================================================================================= A: the question of a waiting row

ExistAsk::ExistAsk(MainWindow *mw) : QObject(mw), m_mw(mw)
{
    setObjectName(QStringLiteral("existAsk"));
    TransferService *ts = mw->core() ? mw->core()->transfers() : nullptr;
    if (!ts)
        return;
    connect(ts, &TransferService::existingFilesFound, this, [this](const QString &id) { ask(id, false); });
    connect(ts, &TransferService::transferRemoved, this, [this](const QString &id, bool upload) {
        if (!upload)
            forget(id);
    });
    connect(ts, &TransferService::transferChanged, this, [this](const TransferInfo &t) {
        // answered in another way (the local API, the files went away): nothing to ask any more
        if (t.existWait != 2)
            forget(t.id);
    });
    mw->installEventFilter(this);   // minimised and back
    if (TrayController *tray = TrayController::of(mw))
        connect(tray, &TrayController::hiddenChanged, this, [this](bool hidden) {
            if (!hidden)
                schedulePump();
        });
}

ExistAsk *ExistAsk::of(const MainWindow *mw)
{
    return mw ? mw->findChild<ExistAsk *>(QStringLiteral("existAsk"), Qt::FindDirectChildrenOnly) : nullptr;
}

void ExistAsk::ask(const QString &id, bool byUser)
{
    if (id.isEmpty())
        return;
    if (m_dlg && m_dlgId == id) {
        m_dlg->show();
        m_dlg->raise();
        if (byUser)
            m_dlg->activateWindow();
        return;
    }
    m_queue.removeAll(id);
    if (byUser)
        m_queue.prepend(id);
    else
        m_queue << id;
    schedulePump();
}

void ExistAsk::schedulePump()
{
    if (m_pumpQueued)
        return;
    m_pumpQueued = true;
    QTimer::singleShot(0, this, [this] {
        m_pumpQueued = false;
        pump();
    });
}

bool ExistAsk::mainShown() const
{
    if (TrayController *tray = TrayController::of(m_mw))
        if (tray->isHiddenToTray())
            return false;
    return m_mw->isVisible() && !m_mw->isMinimized();
}

void ExistAsk::pump()
{
    if (m_dlg || m_queue.isEmpty() || !mainShown())
        return;   // while the window is away the rows say that they wait; it opens when the window is back
    open(m_queue.takeFirst(), false);
}

void ExistAsk::open(const QString &id, bool byUser)
{
    const TransferInfo t = m_mw->core()->transfers()->transfer(id);
    if (t.id.isEmpty() || t.existWait != 2) {
        schedulePump();
        return;
    }
    auto *dlg = new ExistingFilesDialog(t, m_mw);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowModality(Qt::NonModal);
    m_dlg = dlg;
    m_dlgId = id;
    connect(dlg, &QDialog::finished, this, [this, dlg, id] {
        const bool current = m_dlgId == id;
        if (current) {
            m_dlg = nullptr;
            m_dlgId.clear();
            if (dlg->answer() != ExistingFilesDialog::kNoAnswer)   // closed without a button: the row waits
                m_mw->core()->transfers()->answerExisting(id, dlg->answer());
        }
        schedulePump();
    });
    const bool takeFocus = byUser || QGuiApplication::applicationState() == Qt::ApplicationActive;
    dlg->setAttribute(Qt::WA_ShowWithoutActivating, !takeFocus);
    dlg->show();
    if (takeFocus) {
        dlg->raise();
        dlg->activateWindow();
    }
    qInfo("octomx: files of a new download are in its folder already: the question is shown");
}

void ExistAsk::forget(const QString &id)
{
    m_queue.removeAll(id);
    if (m_dlg && m_dlgId == id) {
        m_dlgId.clear();   // its finished() gives no answer
        ExistingFilesDialog *d = m_dlg;
        m_dlg = nullptr;
        d->reject();
    }
}

bool ExistAsk::eventFilter(QObject *o, QEvent *e)
{
    if (o == m_mw && (e->type() == QEvent::WindowStateChange || e->type() == QEvent::Show) && !m_queue.isEmpty())
        schedulePump();
    return QObject::eventFilter(o, e);
}

// ================================================================================= the window's starts

WindowStart::WindowStart(Core *core, bool again) : m_core(core)
{
    if (m_core && m_core->transfers())
        m_core->transfers()->setStartMode(int(IfExists::Ask), again);
}

WindowStart::~WindowStart()
{
    if (m_core && m_core->transfers())
        m_core->transfers()->clearStartMode();
}

// ================================================================================= B: here already

namespace {
std::atomic<int> s_checks{0};
}

int checksRunning()
{
    return s_checks.load();
}

StartedList startChecked(QWidget *parent, Core *core, const QList<CheckedStart> &starts, std::function<void(const StartedList &)> done)
{
    StartedList now;
    QList<CheckedStart> later;
    for (const CheckedStart &s : starts) {
        if (s.here.isEmpty() || !s.asks) {
            WindowStart ws(s.asks ? core : nullptr);
            const QString id = s.run(false);
            if (!id.isEmpty())
                now << qMakePair(s.tag, id);
        } else {
            later << s;
        }
    }
    if (later.isEmpty())
        return now;
    // is each file still there? Off the main thread (a folder on a network drive never makes the window wait)
    QStringList paths;
    for (const CheckedStart &s : std::as_const(later))
        for (const HereFile &h : s.here)
            paths << h.path;
    QPointer<QWidget> owner(parent);
    ++s_checks;
    QThreadPool::globalInstance()->start([owner, core, later, paths, done] {
        QSet<QString> there;
        for (const QString &p : paths)
            if (QFileInfo(p).isFile() || QFileInfo(p).isDir())
                there.insert(p);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [owner, core, later, there, done] {
            --s_checks;
            QList<HereFile> shown;
            QList<CheckedStart> asked;
            StartedList ids;
            for (const CheckedStart &s : later) {
                QList<HereFile> h;
                for (const HereFile &f : s.here)
                    if (there.contains(f.path))
                        h << f;
                if (h.isEmpty()) {   // gone since: as any start
                    WindowStart ws(core);
                    const QString id = s.run(false);
                    if (!id.isEmpty())
                        ids << qMakePair(s.tag, id);
                    continue;
                }
                shown << h.first();
                asked << s;
            }
            if (!asked.isEmpty()) {
                AlreadyHereDialog dlg(shown, owner);
                if (dlg.ask() == AlreadyHereDialog::Again) {
                    for (int i = 0; i < asked.size(); ++i) {
                        WindowStart ws(core, !shown.at(i).torrentRow);
                        const QString id = asked.at(i).run(!shown.at(i).torrentRow);
                        if (!id.isEmpty())
                            ids << qMakePair(asked.at(i).tag, id);
                    }
                }
            }
            if (done && !ids.isEmpty())
                done(ids);
        });
    });
    return now;
}

} // namespace mx::ui

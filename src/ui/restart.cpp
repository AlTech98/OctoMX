// SPDX-License-Identifier: GPL-3.0-or-later
// [lang-1] start OctoMX again (see restart.h)
#include "ui/restart.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QThread>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>

#include "ui/main_window.h"
#include "ui/os_integration.h"
#include "ui/tray.h"
#include "ui/update_ui.h"

namespace mx::ui {

std::function<bool(const QString &text)> g_askRestartHook;
std::function<void()> g_restartQuitHook;

namespace {
bool g_restart = false;
bool g_started = false;   // the new process runs already (it waits for this one to end)
qint64 g_startedPid = 0;
qint64 g_startedStamp = 0;      // [lang-1] review 3: its start time (UpdateController::processStartStamp), 0 unknown
QElapsedTimer g_startedClock;   // since it was started: near its give-up time this one waits for its decision
constexpr qint64 kDecisionMs = 10000;
}

bool askRestart(QWidget *parent, const QString &text)
{
    if (g_askRestartHook)
        return g_askRestartHook(text);
    QMessageBox box(QMessageBox::Question, QObject::tr("OctoMX"), text, QMessageBox::NoButton, parent);
    box.setObjectName(QStringLiteral("restartQuestion"));
    box.setTextFormat(Qt::PlainText);
    QPushButton *now = box.addButton(QObject::tr("Restart Now"), QMessageBox::AcceptRole);
    now->setObjectName(QStringLiteral("restartNow"));
    now->setToolTip(QObject::tr("Close OctoMX safely and start it again at once. Transfers continue after the restart."));
    QPushButton *later = box.addButton(QObject::tr("Later"), QMessageBox::RejectRole);
    later->setObjectName(QStringLiteral("restartLater"));
    later->setToolTip(QObject::tr("Keep working; the change shows the next time OctoMX starts."));
    box.setDefaultButton(now);
    box.setEscapeButton(later);
    box.exec();
    return box.clickedButton() == now;
}

bool requestRestart(MainWindow *mw)
{
    qInfo("octomx: restart requested (a new interface language)");
    if (g_restartQuitHook) {   // tests: nothing is started, the hook stands for the quit
        g_restart = true;
        g_restartQuitHook();
        return true;
    }
    if (!mw)
        return false;
    // the new process first (it waits until this one has ended): when it cannot start, OctoMX keeps running
    // and says so. With an update waiting to be installed the program is started after the quit, as an
    // update restart does (app/main.cpp: finishOnExit, else startAgainIfRequested)
    if (!UpdateController::hasPendingInstall()) {
        if (!UpdateController::startProgramAgain(true, &g_startedPid)) {
            QMessageBox box(QMessageBox::Warning, QObject::tr("OctoMX"),
                            QObject::tr("OctoMX could not start itself again, so it keeps running.\n\n"
                                        "Close it and start it again to see the new language."),
                            QMessageBox::Ok, mw);
            box.setObjectName(QStringLiteral("restartFailed"));
            box.exec();
            return false;
        }
        g_started = true;
        g_startedStamp = UpdateController::processStartStamp(g_startedPid);
        g_startedClock.start();
    }
    g_restart = true;
    if (TrayController *tray = TrayController::of(mw))
        tray->quitNow();
    else
        emit mw->quitRequested();
    return true;
}

bool restartRequested()
{
    return g_restart;
}

bool startAgainIfRequested()
{
    if (!g_restart)
        return false;
    if (g_started) {
        // [lang-1] review 2: the new process waits for this one at most UpdateController::kPreviousWaitMs and
        // then gives up (never two on one profile). When this one took longer to quit, the new one is gone:
        // start it now, so the user is not left without OctoMX
        // review 3: the same pid with another start time is another program (the number was reused); and near
        // the moment the new one gives up, this one waits for its decision, so it cannot give up just after
        // this one looked (then nothing would start)
        const auto alive = [] {
            if (!UpdateController::processRunning(g_startedPid))
                return false;
            return g_startedStamp == 0 || UpdateController::processStartStamp(g_startedPid) == g_startedStamp;
        };
        const qint64 giveUp = UpdateController::kPreviousWaitMs;
        if (g_startedClock.isValid() && g_startedClock.elapsed() > giveUp - kDecisionMs)
            while (alive() && g_startedClock.elapsed() < giveUp + kDecisionMs)
                QThread::msleep(50);
        if (alive())
            return false;
        qInfo("octomx: restart: the new OctoMX (pid %lld) gave up waiting for this one to end, starting it again", g_startedPid);
    }
    g_restart = false;
    g_started = false;
    return UpdateController::startProgramAgain(true, &g_startedPid);
}

void setRestartStartedForTest(qint64 pid, qint64 stamp)
{
    g_restart = g_started = pid >= 0;
    g_startedPid = qMax<qint64>(0, pid);
    g_startedStamp = stamp;
    g_startedClock.invalidate();
}

} // namespace mx::ui

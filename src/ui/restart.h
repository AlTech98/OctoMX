// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [lang-1] start OctoMX again (a new interface language takes effect at the next start).
//
// requestRestart() first starts the same program file with the options of this run, without a language
// forced for this run (--language, MX_LANGUAGE: the new choice must show); the new process waits until this
// one has ended (the single-instance rule, MX_UPDATE_WAIT_PID as for an update restart). Only when it has
// started does the normal safe quit run (every download written and synced, app/main.cpp); when it cannot
// start, OctoMX says so and keeps running. With an update waiting to be installed, the start comes after
// the quit as before (app/main.cpp: finishOnExit(), else startAgainIfRequested()).
#pragma once

#include <functional>

#include <QtCore/QString>

class QWidget;

namespace mx::ui {

class MainWindow;

// "OctoMX shows ... after a restart. Restart now?" with Restart Now / Later; true = Restart Now
bool askRestart(QWidget *parent, const QString &text);
// tests: answers askRestart() (true = Restart Now) and receives its text
extern std::function<bool(const QString &text)> g_askRestartHook;

// false: OctoMX could not start again and keeps running (the user was told)
bool requestRestart(MainWindow *mw);
bool restartRequested();
// app/main.cpp after the event loop: start the program again when a restart was asked for (false = none)
// When the new process was started first but gave up waiting for this one (it took longer than
// UpdateController::kPreviousWaitMs to quit), it is started again here.
bool startAgainIfRequested();
// tests: a restart that started a new process with this pid (-1: no restart)
void setRestartStartedForTest(qint64 pid, qint64 stamp = 0);   // stamp: its start time, 0 unknown
// tests: replaces both the start and the quit of requestRestart() (UpdateController::s_startHook sees
// the arguments when startAgainIfRequested() is called)
extern std::function<void()> g_restartQuitHook;

} // namespace mx::ui

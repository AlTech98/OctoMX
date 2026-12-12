// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-11] L-a OctoMX: programs it starts (the I2P router, a player, the file manager, the updater, a sound
// player, ...). OctoMX raises its own open-file limit at the start (ProcessMemory::raiseFileLimit); a program
// it starts gets back the limit OctoMX was started with, set in the child before it runs. Every place that
// starts a program goes through prepare() or startDetached() here. (Windows has no such limit.)
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

class QProcess;

namespace mx::child {

// the soft open-file limit the program was started with (called before it is raised)
void setStartFileLimit(qint64 soft);
qint64 startFileLimit();   // -1: not raised
// the child restores the start limit before the program runs (Unix)
void prepare(QProcess *p);
// QProcess::startDetached with prepare()
bool startDetached(const QString &program, const QStringList &args = {}, const QString &workDir = QString(), qint64 *pid = nullptr);

} // namespace mx::child

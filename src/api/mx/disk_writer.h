// SPDX-License-Identifier: GPL-3.0-or-later
// [freeze-611] Files that are replaced whole (the settings, the state record) written by one thread of their own, so
// that the thread that asks for a save never waits for the disk. A save was a QSaveFile on the main thread with one or
// two syncs: on a busy disk 0.1 to 0.9 s each (measured), the window frozen meanwhile, and a menu open at that moment
// held the pointer of the whole X11 desktop.
//
// The rules:
// - in order: the writes are done in the order they were asked for, one at a time;
// - the newest content of one file wins: a write asked for a file whose earlier write has not started yet replaces
//   that one (it is dropped, the new one goes to the end of the queue);
// - the same syncs as before: the content is synced before it replaces the old file (QSaveFile: written beside, put
//   in place by a rename), so a stop at any moment leaves the old file or the new one;
// - an error is told to the one who asked (done(false, error), on the thread of `context`), as before;
// - flush() waits until what was asked for is on the disk: at the end of the program and wherever a caller relies on
//   it (JsonSettings::sync()). The writer is flushed again when the program ends (its destructor).
// pending() gives the newest content asked for a file that is not written yet, for the few readers that read a file
// of this process right after asking for its save.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QObject>
#include <QtCore/QString>

#include <functional>

namespace mx::diskwriter {

enum Sync {
    SyncBeforeReplace = 1,   // durable::syncFile before the commit (the settings, as before)
};

using Done = std::function<void(bool ok, const QString &error)>;

// Queue the replacement of `path` by `data` (folders are made). Returns at once. `done` runs on the thread of
// `context` while it exists (no context: not called).
void replace(const QString &path, const QByteArray &data, int flags = 0, QObject *context = nullptr, Done done = {});
// Wait until every write asked for `path` (every write when empty) is done. timeoutMs < 0: no limit. False when the
// time ran out first.
bool flush(const QString &path = QString(), int timeoutMs = -1);
// The newest content asked for `path` and not yet written (true), else false.
bool pending(const QString &path, QByteArray *data = nullptr);
// Writes done since the program started (tests).
int writesDone();
// Test seam: every write takes `ms` longer (a busy disk), on the writer's thread.
void setWriteDelayForTest(int ms);

} // namespace mx::diskwriter

// SPDX-License-Identifier: GPL-3.0-or-later
// [freeze-611] Once a quit has begun, nothing of OctoMX holds the pointer or the keyboard and nothing new shows.
//
// Under X11 an open menu (any popup: a context menu, a combo box list, the tray menu) grabs the pointer and the
// keyboard of the whole desktop; while the main thread waited for the disk during a quit, the desktop could not be
// used (measured: another client gets AlreadyGrabbed until the menu closes). begin() therefore, before anything waits:
// - closes every popup and tooltip (the grab ends with them) and rejects every dialog that runs its own loop;
// - hides the tray icons (no tray menu can open any more);
// - from then on closes, as soon as it shows, every new popup, tooltip and window but the closing window
//   ("closingWindow": the safe quit's progress, the one window a quit may show).
// begun() is asked by the places that would show something: restore(), the tray notices.
// afterNestedLoops() runs a step of the quit only when the program is back in its main loop: a quit asked for while a
// dialog or a menu ran its own loop (a SIGTERM arrives in any loop) no longer waits inside that loop with the dialog
// still open; the dialogs were closed by begin(), their loops end at once. A loop that does not end (not a dialog)
// is waited for at most maxWaitMs, then the step runs where it is, as before.
#pragma once

#include <functional>

class QObject;

namespace mx::ui::quit {

void begin();
bool begun();
void afterNestedLoops(QObject *context, std::function<void()> step, int maxWaitMs = 2000);
// tests: back to "no quit begun"
void resetForTest();

} // namespace mx::ui::quit

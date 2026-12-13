// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [lang-1] make room for translated texts that do not fit their control.
//
// The windows of OctoMX place their controls at fixed design positions (the classic look), measured for
// the English texts. A translation is often longer. When a language other than English shows, every window
// is fitted the first time it is shown, by general means and only where a text does not fit (the rules of
// kit/fit_check.h find them):
//   1. a window of fixed size (dialogs, Settings, the wizard) grows wider by the factor its cut texts need
//      (measured per window, at most kMaxStretch and the screen's width): every control keeps its place in
//      proportion, so the window looks the same, only wider;
//   2. a control whose text is still cut takes the free room beside it (to the right; a right-aligned
//      text or a push button to the left as well), never over another control;
//   3. a static text that still does not fit wraps onto more lines when there is free room below it, and a
//      wrapped text grows downwards into free room.
// English is never fitted: its layout stays exactly the designed one. MX_NO_FIT=1 switches the fitter
// off (the fit detector's "before" numbers).
#pragma once

#include <QtCore/QList>

class QWidget;

namespace mx::ui::fit {

constexpr double kMaxStretch = 1.35;

// on: every window is fitted when it is first shown (translation.cpp switches it on for a translation)
void setAutoFit(bool on);
bool autoFit();
// fits the window now (again); returns the number of cut texts that are left
int fitWindow(QWidget *window);

// [lang-3] a row of buttons of one width each (the main window's page buttons): the widths when a translated
// text needs more than `each`. Unchanged (every button `each`) when every need fits; otherwise a button that
// needs more gets what it needs from the spare room of the others, which keep the same width among themselves
// and never less than their own need. The row keeps its length (the sum is each * needs.size()); when the
// needs together are longer, the short texts keep their room and the long ones share the rest evenly.
QList<int> shareRow(const QList<int> &needs, int each);

} // namespace mx::ui::fit

// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [lang-1] does every text fit its control? The rules of the fit detector (tests/ui/lang_fit.cpp,
// ctest ui_langfit_*) and of the script verb `fit-check`.
//
// A finding is one of:
//   Cut           the text needs more room than the control gives it: push buttons, check boxes, radio
//                 buttons, QLabel (one line: width; word wrap: height), the classic StaticText and WrapLabel,
//                 thin buttons and tabs, group box titles, the items of a drop-down list (each one, as it
//                 shows when chosen), the place holder of an edit, a vertical button.
//   Overlap       the drawn text of a control reaches into the rectangle of a sibling control.
//   Untranslated  (pseudo-language only) a visible text, window title or tool tip with words outside the
//                 pseudo-language's [brackets]: a text that does not go through tr().
//   Header        the title of a list column is wider than the column (reported, not counted as cut:
//                 the user can widen the column, and the tool tip shows the title).
// Not checked: the cells of lists (they elide on purpose and show the whole text as a tool tip), texts made
// to fit on purpose (MenuButton's fitter and any widget with the property "mxFitted" = true), hidden widgets.
#pragma once

#include <QtCore/QList>
#include <QtCore/QString>

class QWidget;

namespace mx::ui::fit {

// Accel: two controls shown together (or two entries of one menu) with the same '&' letter
enum class Kind { Cut, Overlap, Untranslated, Header, Accel };

struct Finding {
    Kind kind = Kind::Cut;
    QString path;       // object path inside the window: "settingsPage_misc/QCheckBox#set_misc_x"
    QString cls;        // class name
    QString text;       // the text (plain, without the accelerator '&')
    int need = 0;       // pixels the text needs (width; height for wrapped texts)
    int have = 0;       // pixels the control gives it
    QString where;      // Overlap: the neighbour; Untranslated: "text", "tool tip", "title"
    QWidget *widget = nullptr;   // the control (valid while the window lives; kit/fit_layout.cpp)
    QString describe() const;
};

QString kindName(Kind k);
// the text as it shows: '&' accelerators removed ("&&" stays one '&'), a tab and what follows removed
QString plain(const QString &text);
// every finding in a window (top-level widget) and its visible children
QList<Finding> check(QWidget *window, bool pseudo);
// pseudo-language: true when the text has a word that is not inside the [brackets] of a translation
bool looksUntranslated(const QString &text);
// the '&' letter of a text (lower case), or a null QChar
QChar mnemonic(const QString &text);

} // namespace mx::ui::fit

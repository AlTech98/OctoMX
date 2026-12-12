// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI [ui-g]: plain explanations of the menu entries that do not say it all ("Enter Remote
// Queue", "Perm add to list" ...), shown as menu tool tips and in the status bar while hovered.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QRect>
#include <QtCore/QString>

class QMenu;
class QWidget;

namespace mx::ui::tips {

// the explanation of a common context-menu entry (by its text without '&'), or an empty string
QString forMenuEntry(const QString &text);

// Gives every entry of `menu` (and its submenus) without a tool tip the explanation from `extra` or
// forMenuEntry(), as tool tip and status tip, and shows the tool tips (QMenu::setToolTipsVisible).
// Entries that need none (their text is the whole story) keep the default (no tip).
void explainMenu(QMenu *menu, const QHash<QString, QString> &extra = {});

// A plain tip broken into lines of at most `designWidth` design px (scaled) in the tool-tip font, bounded()
QString wrapped(const QString &text, int designWidth = 320);

// [iss-13] At most kTipMaxChars characters of a tip are shown (then "..."); a line is at most about kTipLineChars
// characters wide (wrapped at a space or after a path's "/" or "\\", or inside a word longer than the line); at most
// kTipMaxLines lines after wrapping (the last one ends with "...")
constexpr int kTipMaxChars = 2000;
constexpr int kTipLineChars = 80;
constexpr int kTipMaxLines = 25;
QString bounded(const QString &text);

// [iss-13] The one function that shows a tool tip: always plain text (also outside text: a file name that looks like
// HTML is shown as its characters), bounded(). Same arguments as QToolTip::showText. Tips of widgets and of the
// items of Qt's item views and headers go through it (installToolTipWrapper). The tip of an item comes from the
// model's Qt::ToolTipRole: a delegate's own helpEvent() is never called for a tip (src/ui has none; the source check
// of tests/ui/tst_iss13.cpp refuses a new one).
void show(const QPoint &globalPos, const QString &text, QWidget *w = nullptr, const QRect &rect = QRect());

// Application-wide: long plain tool tips of widgets are shown wrapped at a readable width, just below
// the widget (so they never cover the button they explain). Called by installClassicLook().
void installToolTipWrapper(QObject *app);

} // namespace mx::ui::tips

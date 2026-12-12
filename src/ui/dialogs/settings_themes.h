// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: Settings > Appearance > Themes, and the questions around themes. [theme-1]
//
//   buildThemesPage(d)              the page: the list of themes (built-in and installed) with name,
//                                   author and a preview; Apply, Install From File..., Remove, Open Themes
//                                   Folder, Export Current Look As Theme..., Reset To Theme
//   askInstallTheme(parent, file)   every way a theme file comes in (double-click, command line, a second
//                                   instance, drop on the window, the macOS Finder, Install From File...):
//                                   the file is read once, checked, shown (name, author, preview) and,
//                                   after the user said yes, those same bytes are installed and applied
//   offerKeepTheme(parent, prev)    "Keep this theme?" after a theme from outside was applied: going back
//                                   by itself after 15 seconds, so a theme that makes the window unusable
//                                   cannot lock anyone out
//
// Every text of a theme is shown as plain text (themes::plainText, Qt::PlainText), never as rich text.
// Tests replace the questions with setThemeQuestionHook().
#pragma once

#include <functional>

#include <QtCore/QString>
#include <QtCore/QStringList>

class QWidget;

namespace mx::ui {

class SettingsDialog;
namespace themes {
struct ThemeData;
struct Entry;
}

void buildThemesPage(SettingsDialog *d);

bool askInstallTheme(QWidget *parent, const QString &file);
void offerKeepTheme(QWidget *parent, const QString &previousId);

// what: "install" (askInstallTheme: true = install and apply), "keep" (offerKeepTheme: true = keep);
// the hook answers instead of the dialog
using ThemeQuestionHook = std::function<bool(const QString &what, const themes::ThemeData &theme, const QStringList &notes)>;
void setThemeQuestionHook(const ThemeQuestionHook &h);

// "Night Sky by Ann": a theme's name and author as plain text
QString themeTitle(const themes::ThemeData &t);
// the text of a theme in the Theme menus and the Theme: box: a built-in theme's name, an installed one's
// marked "(installed)", so a theme from someone else can never pass for a built-in one
QString themeMenuName(const themes::Entry &e);
// a message box of the theme code: the text as plain text (it may quote a theme's values or file names)
void themeMessage(QWidget *parent, const QString &text);

} // namespace mx::ui

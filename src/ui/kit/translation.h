// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: the language of the interface. [ui-g] the user's translation file, [lang-1] the shipped
// languages, the system language, the pseudo-language and the forced language of tests and pictures.
//
// Which language shows, first match wins:
//   1. the forced language: --language <code> on the command line, MX_LANGUAGE=<code>, or a script that
//      starts with "language <code>" (tests and pictures; never stored)
//   2. misc/languageFile: a Qt translation (.qm) the user loaded with "Load Language From File..."
//   3. misc/language: "system" (default: the system's language when OctoMX ships it, else English),
//      "en", or the code of a shipped language ("it", later "es", "fr", "de", "pt_BR", "ru")
// The shipped translations are compiled into the program (resources ":/i18n/octomx_<code>.qm", made by
// lrelease from translations/octomx_<code>.ts) together with Qt's own translation of its standard dialogs
// and buttons (":/i18n/qtbase_<code>.qm"). The language is chosen once at start, before any window is
// built: a change in Settings takes effect after a restart (Settings offers it), so no window ever shows
// two languages. Numbers, dates and the decimal point follow the language (QLocale::setDefault); English
// keeps the system's formats as before.
//
// "pseudo" is the test language: every text through tr() comes back about 40 % longer, with accented
// letters and in [brackets] (tests/ui/lang_fit.cpp finds the texts that are cut or not translated).
#pragma once

#include <QtCore/QList>
#include <QtCore/QString>

namespace mx {
class Settings;
}

namespace mx::ui::translation {

struct Language {
    QString code;   // "en", "it", "pt_BR"
    QString name;   // in its own language: "English", "Italiano", "Português (Brasil)"
};

// English first, then every translation compiled into the program (not the pseudo-language)
QList<Language> shippedLanguages();
bool isShipped(const QString &code);
// "Italiano" for "it"; the code itself when unknown
QString languageName(const QString &code);
// the shipped language the system asks for (QLocale::system().uiLanguages()), else "en"
QString systemLanguage();
// [lang-2a] the same for a list of languages in the order of preference ("pt-PT", "pt"): the first one that
// OctoMX ships, by language and country, by language, or by language alone for a language shipped for one
// country only (pt_PT -> pt_BR); English or a list without any shipped language -> "en"
QString languageFor(const QStringList &uiLanguages);
// [lang-2b] tests: the system's languages in order of preference instead of QLocale::system()'s (an empty list:
// the system's again), so a test that expects an English system says so instead of assuming it
void setSystemLanguagesForTests(const QStringList &uiLanguages);
// a misc/language value -> the language that shows: "system" / "" -> systemLanguage(); an unknown code -> "en"
QString resolve(const QString &setting);

// Installs the language (its translation, Qt's translation and its number formats); "en" removes
// them. False (and English) when the code is neither shipped nor "pseudo".
bool setLanguage(const QString &code);
// the language that shows now ("en", "it", "pseudo"; a user's file: its language or "file")
QString currentLanguage();
// [lang-1] review 3: the program's translation of a shipped language, not installed (the screen capture of an
// English run renders the check language with it); null when not shipped. The caller owns it.
}   // namespace mx::ui::translation
QT_BEGIN_NAMESPACE
class QTranslator;
QT_END_NAMESPACE
namespace mx::ui::translation {
QTranslator *shippedTranslator(const QString &code);

// [lang-1] --language / MX_LANGUAGE / a script's "language" line: wins over the settings; empty = none
void setForcedLanguage(const QString &code);
QString forcedLanguage();

// [ui-g] the user's .qm file. An empty path removes it. False (and the language stays) when the file
// is not a Qt translation.
bool apply(const QString &qmPath, QString *error = nullptr);
// the file that is installed now (empty = none)
QString current();
// True when `path` is a Qt translation file that QTranslator can load.
bool isTranslationFile(const QString &path);
// At start: the forced language, else misc/languageFile, else misc/language. Later changes of the
// settings are not applied to the running program (see above).
void follow(mx::Settings *settings);
// the language the settings ask for now (what follow() would show at the next start)
QString wantedLanguage(mx::Settings *settings);
// [lang-1] the language the settings ask for, a language forced for this run (--language, MX_LANGUAGE) left
// out: what a restart shows, since requestRestart() starts the program again without the forced language
QString nextStartLanguage(mx::Settings *settings);

// The English source of a text that was translated in this run (empty when unknown): code that looks
// texts up by their English wording (the tool tips of menu entries) uses it.
QString sourceOf(const QString &translated);
// the state of a shipped translation in its own words ("Machine translation, awaiting human review"),
// from the message "Translation status" of its file; empty for English
QString statusOf(const QString &code);
// grows each time the translators change (code that keeps translated texts compares it to refresh them)
int generation();
// the pseudo-language form of an English text (placeholders, accelerators, tags and links kept)
QString pseudo(const QString &source);

} // namespace mx::ui::translation

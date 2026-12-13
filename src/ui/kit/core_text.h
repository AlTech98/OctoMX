// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [lang-1] the texts of the lower layers (core, engine, networks, schema), translated where they show.
//
// The core keeps every text it builds in English (mx/ui_text.h: MX_TR). The interface passes such a text
// through coreText() right before it shows it: the English wording is looked up among the collected texts
// (src/ui/kit/core_texts_gen.h, made by tools/lang-update.sh): the exact texts, the counted nouns ("3 peers",
// with the plural form of the language) and the templates with places for values ("Remotely Queued (%1)").
// tools/lang/collect.py reads the kind of each place from the .arg(...) that fills it: t = a text of ours
// (MX_TR, countNoun, programText()), n = a number the program wrote, e = maybeProgramText(): translated only
// when the whole value is in the exact table or a counted noun, o = anything else (names, paths, addresses,
// texts of other programs and users), shown exactly as it is.
//
// The rule (review 2): a piece of the text is translated only when EVERY reading of the whole text (every
// template that matches it, in each way it matches, the exact table, a counted noun) takes that piece for
// text of ours. An o value is therefore never translated, whatever it holds: the template that really made the
// text always matches and reads it as o. The sentence's own words are those of the frame: among the readings
// whose own words are all free of such values, the one that leaves the least English, then the one with the
// most words of its own. An n place only takes a value that looks like a number. A program text that a
// generic template could also read with a value of someone else stays English: the lower layer then gives it
// a sentence of its own (collect.py refuses templates that are only punctuation around a value of someone else,
// and places side by side). A text it does not know stays as it is; nothing is split into parts except
// lines (coreTextLines()). English costs nothing.
//
// The cells that pass a whole text through coreText() hold only texts the program made (with names etc. in
// places): transfer and source status, errors and diagnosis of transfers, network headline / detail and the
// Soulseek state, chat Join / Part / System / Error lines and the chat status, update errors, preview reasons,
// kept-file reasons, the library scan note, the search "suspect" note, the Connection Test. Values from
// other users (whois answers, file names, chat messages) are never passed through it.
//
// settingText(): the labels and choices of the settings schema (src/api/settings_schema.cpp), collected
// into src/ui/kit/schema_texts_gen.h the same way.
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

#include "mx/typed_text.h"

namespace mx::ui {

QString coreText(const QString &english);
// [lang-1] review 3: a text made typed (mx/typed_text.h): the template translated, each value as its kind says
// (a value of someone else as it is, a number with the language's mark and unit, a text of ours translated);
// no reading. A ShownText without its pieces (made with ShownText::untyped) is read like a QString.
QString coreText(const TypedText &typed);
QString coreText(const ShownText &shown);
QString coreTextLines(const ShownText &shown);
QStringList coreTexts(const QStringList &english);
// [lang-1] a text of several lines, each line a whole text of the program (the Connection Test, the network
// detail, the diagnosis of a transfer): each line through coreText(). Lines are the only parts: the core
// writes one text per line and never puts a value of someone else on a line of its own.
QString coreTextLines(const QString &english);
QString settingText(const QString &english);

namespace coretext {
// tests and the update tool: every collected template / noun / schema text (English)
QStringList templates();
QStringList nouns();
QStringList nounPlurals();
// [plural-1] the counted sentences (MX_TN): the plural template (the source), [plural-2] its disambiguation (empty
// when none) and the English for 1
struct CountedText {
    QString numerus, disambiguation, one;
};
QList<CountedText> countedTexts();
// the kinds of a template's places, %1 first ("to": %1 our text, %2 as it is); empty: every place as it is
QString placeKinds(const QString &english);
// [lang-1] review 3: a template only ever made typed (MX_TT): the reading of strings does not try it
bool typedOnly(const QString &english);
// the templates that match the whole text (tests: a text two templates can explain is ambiguous)
QStringList matchingTemplates(const QString &english);
QStringList schemaTexts();
// the tests of the translated screen: coreText() in the language shown, each value shown as it is (o; an e
// that is not one of ours; an n that is no number) between \x01 and \x02
QString keptMarked(const QString &english);
// forget the cached translations (after the language changed; tests)
void clearCache();
// keptMarked() of a typed text
QString keptMarked(const TypedText &typed);
// tests: the bytes the cache holds (at most 16 MiB), and whether the text just read ran out of its work budget
qint64 cacheBytes();
bool lastTextOverBudget();
} // namespace coretext

} // namespace mx::ui

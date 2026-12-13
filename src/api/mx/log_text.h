// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-10] Text of the user or of other people in a log line: a search, a file or folder name, a path, an address
// or host name, a link, a user name, a room, chat, text a peer or a server sent, a router's make and model, the
// name of a network adapter. Such a VALUE goes through userText() where the log line is written: it is written
// «like this», and the problem report (mx/problem_report.h) replaces a marked piece as a whole, whatever words it
// has. A sentence the program composed is not marked as a whole, only the values in it: the report keeps the
// rest, so that the line still tells what happened.
//
//     qCInfo(lcEngine).noquote() << id << "searching by size+name:" << userText(query) << "size" << size;
//     log(QStringLiteral("upload of %1 stopped").arg(userText(name)));
//
// The marks are for the log file only. A text that a person reads (a window, a tool tip, the API, a file other
// than the log) never gets them: a status or error text that is both shown and logged is built once as a
// Sentence (shown() for the window, logged() for the log line), or its values are marked where it is written to
// the log (userValuesIn()). The log window takes the marks off again (withoutUserTextMarks()).
//
// Inside a marked piece « and » are doubled («a»»b» is the name a»b), so a name that holds » does not end the
// piece early, and withoutUserTextMarks() gives back the name exactly.
//
// tests/ui/tst_log_privacy.cpp reads every log line of src/ and fails for an argument that is neither marked nor
// listed as text of the program itself (tests/ui/log_arguments.txt); tests/ui/tst_shown_text.cpp fails when a
// mark reaches a window, the API, the settings file or the Connection Test report, engine_mxcli_no_marks when one
// reaches what mxcli prints.
#pragma once

#include <initializer_list>
#include <string>

#include <QtCore/QByteArray>
#include <QtCore/QList>
#include <QtCore/QPair>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include "mx/typed_text.h"

class QUrl;

namespace mx {

inline constexpr char16_t kUserTextOpen = u'«';    // «
inline constexpr char16_t kUserTextClose = u'»';   // »

QString userText(const QString &text);
QString userText(const QByteArray &utf8);
QString userText(const char *utf8);
QString userText(const std::string &utf8);
QString userText(const QUrl &url);
QString userText(const QStringList &list);     // every item marked, "«a», «b»"
// The text without the marks, every value exactly as it was (for the log window)
QString withoutUserTextMarks(const QString &text);
// A text the program composed, with every one of these values in it marked (longest first, whole words only; a
// value of fewer than 2 characters is left alone): for a status or error text that is also shown, at its log line
QString userValuesIn(const QString &text, const QStringList &values);
// The same for the paths that name the person: the home folder, the program's folder (both kinds of slash)
QString userPathsIn(const QString &text);

// A sentence of the program that holds values of the user or of others, and that is shown and logged: built once
// from one format, shown() has the values as they are, logged() has them marked. [iss-13] Each call fills the lowest
// %n of the program's own text only: a "%1" inside a value put in before (a server name, an adapter name, a path) is
// never filled by a later call, unlike a chain of QString::arg.
//
//     const Sentence s = Sentence(MX_TR("Waiting for the network adapter \"%1\"")).user(bind);   // [lang-1] MX_TR: shown texts are translated
//     status.text = s.shown();  qCInfo(lcNet).noquote() << s.logged();
class Sentence
{
public:
    Sentence() = default;
    explicit Sentence(const QString &format) : m_shown{format, {}}, m_logged{format, {}}, m_typed(format) {}
    Sentence &arg(const QString &programText);   // the lowest %n, the same in both
    Sentence &arg(const Sentence &inner);        // [lang-1] review 3: a sentence of ours in it (typed)
    Sentence &arg(const TypedText &inner);
    Sentence &arg(qint64 n);
    Sentence &user(const QString &value);        // the lowest %n: as it is in shown(), marked in logged()
    Sentence &both(const QString &shown, const QString &logged);   // the lowest %n: a text and its form for the log
    Sentence &operator+=(const Sentence &other);
    Sentence &operator+=(const QString &programText);
    const QString &shown() const { return m_shown.text; }
    const QString &logged() const { return m_logged.text; }
    // [lang-1] review 3: shown() with its values typed (mx/typed_text.h): arg(text) is a text of ours, arg(n) a
    // number, user() a value of someone else. The typed form is filled in one pass too (typed_text.cpp fill())
    const TypedText &typed() const { return m_typed; }
    bool isEmpty() const { return m_shown.text.isEmpty(); }

private:
    // a text and the ranges of it that are values (never searched for a %n again)
    struct Filled {
        QString text;
        QList<QPair<qsizetype, qsizetype>> values;   // start, length
        void fill(const QString &value, const QString *localized = nullptr);
        void append(const Filled &other);
    };
    Filled m_shown, m_logged;
    TypedText m_typed;
};

// [iss-10] The places where text leaves the program (the API's answers, the settings file, the chat sent, the
// status texts of the networks and of I2P, the log window, the transfer rows, notices, the tray, the Connection
// Test report) call shownText(); a test installs a check that is told about every such text that holds « or ».
// Without a check installed it costs one pointer test.
using ShownTextCheck = void (*)(const QString &text, const char *sink);
void setShownTextCheck(ShownTextCheck check);
extern ShownTextCheck g_shownTextCheck;
// [lang-1] MX_SHOWN_TEXT_CAPTURE=<folder>: every text a sink shows is written once to <folder>/<pid>.txt
// ("sink<TAB>text", \\ \\n \\t escaped) for the test of the translated screen (tests/ui/lang_shown.cpp)
extern bool g_captureShown;
void captureShownText(const QString &text, const char *sink);
// [lang-1] review 3: what the interface SHOWED next to its English source: "sink<TAB>lang<TAB>english<TAB>shown",
// the values shown as they are between \x01 and \x02, written \1 and \2 (ui/kit/core_text.h keptMarked())
void captureShownPair(const QString &english, const QString &shownMarked, const QString &lang, const char *sink);
inline void shownText(const QString &text, const char *sink)
{
    if (g_shownTextCheck && (text.contains(QChar(kUserTextOpen)) || text.contains(QChar(kUserTextClose)))) g_shownTextCheck(text, sink);
    if (g_captureShown) captureShownText(text, sink);
}
// [lang-1] round 5: a text with its pieces (typed) is recorded where the interface shows it (coreText records the
// screen); here only its log marks are checked. Read as a string it would not be what the screen shows
inline void shownText(const ShownText &text, const char *sink)
{
    if (g_shownTextCheck && (text.contains(QChar(kUserTextOpen)) || text.contains(QChar(kUserTextClose)))) g_shownTextCheck(text, sink);
    if (g_captureShown && text.typed().isNull()) captureShownText(text, sink);
}

} // namespace mx

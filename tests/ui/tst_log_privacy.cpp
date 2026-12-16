// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-10] No user text in clear in a problem report: every log line OctoMX can write is read from the source tree,
// and every argument of it that is not text of the program itself must be marked (mx::userText(), mx/log_text.h) or
// be listed in log_arguments.txt (beside this file) with the reason why it never carries a search, a file name, a
// path, an address, a link, a user name or chat. A new log line with an argument that is neither fails here.
//
// Then each log line with a marked argument is put together as the program would write it, with invented words
// (some of them words of OctoMX's own messages, which the report keeps when they are not marked) in the marked
// places, and the problem report's replacement must leave none of them.
//
//   MX_LOG_ARGS_WRITE=<file>   writes what is neither marked nor listed, in the form of log_arguments.txt, to review
#include <QtCore/QDirIterator>
#include <QtCore/QFile>
#include <QtCore/QLocale>
#include <QtCore/QRegularExpression>
#include <QtTest/QtTest>

#include "mx/log_text.h"
#include "mx/problem_report.h"

using mx::report::Scrubber;

namespace {

QString sourceDir() { return QStringLiteral(MX_SOURCE_DIR); }

// ------------------------------------------------------------------ reading C++ (enough for log statements)

// the text with comments blanked (newlines kept, so line numbers stay), string and character literals kept
QString withoutComments(const QString &t)
{
    QString out = t;
    for (qsizetype i = 0; i < out.size(); ++i) {
        const QChar c = out.at(i);
        if (c == u'"' || c == u'\'') {
            // a raw string R"x(...)x" is not used in log lines; plain literals with escapes
            for (++i; i < out.size() && out.at(i) != c && out.at(i) != u'\n'; ++i)
                if (out.at(i) == u'\\') ++i;
        } else if (c == u'/' && i + 1 < out.size() && out.at(i + 1) == u'/') {
            for (; i < out.size() && out.at(i) != u'\n'; ++i) out[i] = u' ';
        } else if (c == u'/' && i + 1 < out.size() && out.at(i + 1) == u'*') {
            for (; i < out.size() && !(out.at(i) == u'*' && i + 1 < out.size() && out.at(i + 1) == u'/'); ++i)
                if (out.at(i) != u'\n') out[i] = u' ';
            if (i + 1 < out.size()) out[i] = out[i + 1] = u' ';
            ++i;
        }
    }
    return out;
}

// the same text with the insides of string and character literals blanked (to find calls, not words in texts)
QString blankLiterals(const QString &t)
{
    QString out = t;
    for (qsizetype i = 0; i < out.size(); ++i) {
        const QChar c = out.at(i);
        if (c != u'"' && c != u'\'') continue;
        for (++i; i < out.size() && out.at(i) != c && out.at(i) != u'\n'; ++i) {
            if (out.at(i) == u'\\' && i + 1 < out.size()) out[i++] = u' ';
            out[i] = u' ';
        }
    }
    return out;
}

// index of the first character of `stops` outside literals and brackets, from i (or of the bracket that closes)
qsizetype scanTo(const QString &t, qsizetype i, const QString &stops)
{
    int depth = 0;
    for (; i < t.size(); ++i) {
        const QChar c = t.at(i);
        if (c == u'"' || c == u'\'') {
            for (++i; i < t.size() && t.at(i) != c; ++i)
                if (t.at(i) == u'\\') ++i;
        } else if (c == u'(' || c == u'[' || c == u'{') {
            ++depth;
        } else if (c == u')' || c == u']' || c == u'}') {
            if (depth == 0) return i;
            --depth;
        } else if (depth == 0 && stops.contains(c)) {
            return i;
        }
    }
    return i;
}

// splits at `sep` outside literals and brackets
QStringList splitTop(const QString &s, const QString &sep)
{
    QStringList out;
    QString cur;
    int depth = 0;
    for (qsizetype i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == u'"' || c == u'\'') {
            const qsizetype from = i;
            for (++i; i < s.size() && s.at(i) != c; ++i)
                if (s.at(i) == u'\\') ++i;
            cur += s.mid(from, i - from + 1);
            continue;
        }
        if (c == u'(' || c == u'[' || c == u'{') ++depth;
        if (c == u')' || c == u']' || c == u'}') --depth;
        if (depth == 0 && s.mid(i, sep.size()) == sep) {
            out << cur.trimmed();
            cur.clear();
            i += sep.size() - 1;
            continue;
        }
        cur += c;
    }
    out << cur.trimmed();
    return out;
}

QString simplified(const QString &s) { return s.simplified(); }

bool wrappedIn(const QString &e, QChar open, QChar close)
{
    return e.size() >= 2 && e.front() == open && e.back() == close && scanTo(e, 1, QString()) == e.size() - 1;
}

// "..." "..." / QStringLiteral("...") / tr("...") / 'x' / QLatin1Char('x') ...: a literal; its text in *text
bool literal(const QString &e, QString *text)
{
    static const QRegularExpression lit(QStringLiteral(
        R"x(^(?:(?:QStringLiteral|QLatin1String|QLatin1StringView|QByteArrayLiteral|QLatin1Char|QChar|QString|QByteArray|)x"
        R"x(QString::fromLatin1|QString::fromUtf8|QStringView|QObject::tr|tr|QT_TR_NOOP|QCoreApplication::translate)\s*\(\s*)?)x"
        R"x(((?:(?:u8|u|L)?"(?:[^"\\]|\\.)*"\s*)+|'(?:[^'\\]|\\.)+')(?:\s*\))?(?:_s|_L1|_ba)?$)x"));
    const QRegularExpressionMatch m = lit.match(e);
    if (!m.hasMatch()) return false;
    if (text) {
        QString inner;
        static const QRegularExpression piece(QStringLiteral(R"x("((?:[^"\\]|\\.)*)"|'((?:[^'\\]|\\.)+)')x"));
        for (auto it = piece.globalMatch(m.captured(1)); it.hasNext();) {
            const QRegularExpressionMatch p = it.next();
            inner += p.captured(1) + p.captured(2);
        }
        inner.replace(QStringLiteral("\\\""), QStringLiteral("\"")).replace(QStringLiteral("\\n"), QStringLiteral(" "))
            .replace(QStringLiteral("\\\\"), QStringLiteral("\\")).replace(QStringLiteral("\\'"), QStringLiteral("'"));
        *text = inner;
    }
    return true;
}

// "name(inner)" as the whole expression: the inner text, else empty
QString wholeCall(const QString &e, const QString &name)
{
    if (!e.startsWith(name + QLatin1Char('(')) || !e.endsWith(QLatin1Char(')'))) return QString();
    const qsizetype open = name.size() + 1;
    if (scanTo(e, open, QString()) != e.size() - 1) return QString();
    return e.mid(open, e.size() - open - 1).trimmed();
}

// marked user text: the whole expression is the call (a .left() after it could cut the mark away)
bool marked(const QString &e)
{
    return !wholeCall(e, QStringLiteral("userText")).isEmpty() || !wholeCall(e, QStringLiteral("mx::userText")).isEmpty();
}

// forms that never carry text: numbers, sizes and counts, network names
bool plainlySafe(const QString &e)
{
    static const QRegularExpression safe(QStringLiteral(
        R"x(^(?:-?\d+(?:\.\d+)?[uUlLfF]*|true|false|nullptr|Qt::\w+|QString\(\))$)x"
        R"x(|^[\w.\->()\[\]]*\.(?:size|count|length|isEmpty|isNull|isValid|elapsed|toInt|toLongLong)\(\)$)x"
        R"x(|^(?:int|qint64|quint64|quint32|qint32|quint16|bool|double|long|unsigned|float|size_t)\([^"]*\)$)x"
        R"x(|^static_cast<(?:int|qint64|quint64|double|long long|unsigned)>\([^"]*\)$)x"
        R"x(|^(?:QString::number|netName|netShortName)\([^"]*\)$)x"));
    return safe.match(e).hasMatch();
}

struct Piece {
    enum Kind { Literal, Marked, Other } kind;
    QString text;   // literal: its text; others: the expression
};

// x.arg(a, b).arg(c) at the top level: the format and the argument lists (false: no such chain)
bool argChain(const QString &e, QString *head, QList<QStringList> *lists, QString *after)
{
    int depth = 0;
    for (qsizetype i = 0; i < e.size(); ++i) {
        const QChar c = e.at(i);
        if (c == u'"' || c == u'\'') {
            for (++i; i < e.size() && e.at(i) != c; ++i)
                if (e.at(i) == u'\\') ++i;
            continue;
        }
        if (c == u'(' || c == u'[' || c == u'{') ++depth;
        else if (c == u')' || c == u']' || c == u'}') --depth;
        else if (depth == 0 && e.mid(i, 5) == QLatin1String(".arg(")) {
            *head = e.left(i).trimmed();
            qsizetype at = i;
            while (e.mid(at, 5) == QLatin1String(".arg(")) {
                const qsizetype close = scanTo(e, at + 5, QString());
                *lists << splitTop(e.mid(at + 5, close - at - 5), QStringLiteral(","));
                at = close + 1;
                while (at < e.size() && e.at(at).isSpace()) ++at;
            }
            *after = e.mid(at).trimmed();
            return true;
        }
    }
    return false;
}

// the parts of one argument expression: literals, marked text and other values
void pieces(const QString &input, QList<Piece> *out)
{
    QString e = simplified(input);
    if (e.isEmpty()) return;
    while (wrappedIn(e, u'(', u')')) e = e.mid(1, e.size() - 2).trimmed();
    QString lit;
    if (literal(e, &lit)) { *out << Piece{Piece::Literal, lit}; return; }
    if (marked(e)) { *out << Piece{Piece::Marked, e}; return; }
    // conversions that write what they get
    for (const char *w : {"qPrintable", "qUtf8Printable", "QString::fromUtf8", "QString::fromLatin1", "QString::fromStdString",
                          "QString::fromLocal8Bit", "QDir::toNativeSeparators"}) {
        const QString inner = wholeCall(e, QString::fromLatin1(w));
        if (!inner.isEmpty() && !inner.contains(QLatin1Char(','))) { pieces(inner, out); return; }
    }
    // a ? b : c (the condition is not written)
    const QStringList q = splitTop(e, QStringLiteral("?"));
    if (q.size() >= 2) {
        const QString rest = q.mid(1).join(QLatin1Char('?'));
        QString guarded = rest;
        guarded.replace(QLatin1String("::"), QString(QChar(1)) + QChar(1));
        const QStringList ab = splitTop(guarded, QStringLiteral(":"));
        if (ab.size() >= 2) {
            pieces(QString(ab.first()).replace(QString(QChar(1)) + QChar(1), QStringLiteral("::")), out);
            pieces(QStringList(ab.mid(1)).join(QLatin1Char(':')).replace(QString(QChar(1)) + QChar(1), QStringLiteral("::")), out);
            return;
        }
    }
    // a + b + c, a % b
    for (const QString &op : {QStringLiteral(" + "), QStringLiteral(" % "), QStringLiteral("+")}) {
        const QStringList parts = splitTop(e, op);
        if (parts.size() > 1 && !parts.contains(QString())) {
            for (const QString &p : parts) pieces(p, out);
            return;
        }
    }
    // x.arg(a, b).arg(c): the format and every argument
    QString head, after;
    QList<QStringList> lists;
    if (argChain(e, &head, &lists, &after)) {
        pieces(head, out);
        for (const QStringList &l : std::as_const(lists))
            for (const QString &x : l) pieces(x, out);
        if (!after.isEmpty()) *out << Piece{Piece::Other, QStringLiteral("(...)") + after};   // .left(), .trimmed() of the whole
        return;
    }
    *out << Piece{Piece::Other, e};
}

struct Statement {
    QString file;     // relative to the source tree
    int line = 0;
    QString call;     // qCInfo, log, ...
    QList<QList<Piece>> args;   // one list per argument (stream operand / function argument)
    QString source;
};

QList<Statement> logStatements()
{
    QList<Statement> out;
    static const QRegularExpression call(QStringLiteral(
        R"x(\b(qC?(?:Debug|Info|Warning|Critical|Fatal)|logMessage|log|sourceLog|wLog|kadLog)\s*\()x"));
    QDirIterator it(sourceDir() + QStringLiteral("/src"), {QStringLiteral("*.cpp"), QStringLiteral("*.h"), QStringLiteral("*.mm")},
                    QDir::Files, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) files << it.next();
    files.sort();
    for (const QString &path : files) {
        const QString rel = path.mid(sourceDir().size() + 1);
        if (rel == QLatin1String("src/api/log_words.h") || rel.startsWith(QLatin1String("src/i2p_router/"))) continue;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QString text = withoutComments(QString::fromUtf8(f.readAll()));
        for (auto m = call.globalMatch(blankLiterals(text)); m.hasNext();) {
            const QRegularExpressionMatch c = m.next();
            const QString name = c.captured(1);
            const QString before = text.mid(qMax<qsizetype>(0, c.capturedStart() - 40), qMin<qsizetype>(40, c.capturedStart()));
            if (before.endsWith(QLatin1String("std::"))) continue;   // the logarithm
            const qsizetype open = c.capturedEnd();
            const qsizetype close = scanTo(text, open, QString());
            const QString inner = text.mid(open, close - open);
            // "void log(const QString &text)": a declaration or a definition, no call
            static const QRegularExpression declaration(QStringLiteral(R"x(^\s*(?:const\s|[\w:<>]+\s*[&*]?\s+[&*]?\w+\s*(?:,|$)))x"));
            if (declaration.match(inner).hasMatch() || (inner.trimmed().isEmpty() && !name.startsWith(QLatin1Char('q')))) continue;
            const qsizetype end = scanTo(text, close + 1, QStringLiteral(";"));
            Statement s;
            s.file = rel;
            s.line = int(text.left(c.capturedStart()).count(QLatin1Char('\n'))) + 1;
            s.call = name;
            s.source = simplified(text.mid(c.capturedStart(), end - c.capturedStart()));
            QStringList operands;
            if (name.startsWith(QLatin1Char('q'))) {
                QStringList pf = splitTop(inner, QStringLiteral(","));
                if (name.startsWith(QLatin1String("qC")) && !pf.isEmpty()) pf.removeFirst();   // the category
                if (!pf.isEmpty() && !pf.first().isEmpty()) operands << pf;                   // qInfo("format %s", x)
                const QString tail = text.mid(close + 1, end - close - 1);
                const QStringList ops = splitTop(tail, QStringLiteral("<<"));
                operands << ops.mid(1);   // the first one is ".noquote()" or nothing
            } else {
                operands = splitTop(inner, QStringLiteral(","));
            }
            for (const QString &o : operands) {
                QList<Piece> p;
                pieces(o, &p);
                s.args << p;
            }
            out << s;
        }
    }
    return out;
}

// log_arguments.txt: "[src/file.cpp]" then one "expression  # why" per line
QHash<QString, QSet<QString>> knownArguments(QStringList *problems)
{
    QHash<QString, QSet<QString>> out;
    QFile f(QFINDTESTDATA("log_arguments.txt"));
    if (!f.open(QIODevice::ReadOnly)) {
        *problems << QStringLiteral("log_arguments.txt not found");
        return out;
    }
    QString file;
    int n = 0;
    for (const QString &raw : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'))) {
        ++n;
        const QString l = raw.trimmed();
        if (l.isEmpty() || l.startsWith(QLatin1Char('#'))) continue;
        if (l.startsWith(QLatin1Char('[')) && l.endsWith(QLatin1Char(']'))) { file = l.mid(1, l.size() - 2); continue; }
        const qsizetype why = l.indexOf(QLatin1String("  # "));
        if (why < 0 || l.mid(why + 4).trimmed().isEmpty()) {
            *problems << QStringLiteral("log_arguments.txt:%1: no reason (\"expression  # why\")").arg(n);
            continue;
        }
        out[file].insert(simplified(l.left(why)));
    }
    return out;
}

// the line as the program writes it: literals as they are, a marked argument = the private text, anything else a number
QString compose(const Statement &s, const QString &secret)
{
    QStringList parts;
    for (const QList<Piece> &arg : s.args) {
        QString a;
        QStringList fills;
        for (const Piece &p : arg) {
            if (p.kind == Piece::Literal) a += (a.isEmpty() ? QString() : QStringLiteral(" ")) + p.text;
            else fills << (p.kind == Piece::Marked ? mx::userText(secret) : QStringLiteral("7"));
        }
        // %1 %2 ... and %s %d of the format take the values in turn; what is left over follows
        static const QRegularExpression slot(QStringLiteral(R"x(%(?:\d|l*[sduxi]|lld|1\$s))x"));
        while (!fills.isEmpty()) {
            const QRegularExpressionMatch m = slot.match(a);
            if (!m.hasMatch()) break;
            a.replace(m.capturedStart(), m.capturedLength(), fills.takeFirst());
        }
        if (!fills.isEmpty()) a += (a.isEmpty() ? QString() : QStringLiteral(" ")) + fills.join(QLatin1Char(' '));
        parts << a;
    }
    return parts.join(QLatin1Char(' '));
}

// a word of the secret (3 letters and more) that the replaced line has more often than the frame around the secret
QString leak(const QString &out, const QString &frame, const QString &secret)
{
    static const QRegularExpression split(QStringLiteral("[\\W_]+"), QRegularExpression::UseUnicodePropertiesOption);
    for (const QString &w : secret.split(split, Qt::SkipEmptyParts))
        if (w.size() >= 3 && out.count(w, Qt::CaseInsensitive) > frame.count(w, Qt::CaseInsensitive)) return w;
    return QString();
}

} // namespace

class TstLogPrivacy : public QObject {
    Q_OBJECT
private slots:
    void marks();
    void markedTextIsReplaced_data();
    void markedTextIsReplaced();
    void legacyNameSearchLine();
    void namesWithMarks();
    void valuesInSentences();
    void reportSample();
    void everyArgumentIsKnown();
    void everyMarkedLineIsReplaced();
    void printfArgumentsAreUtf8();
    void lettersOfOtherScripts();
};

void TstLogPrivacy::marks()
{
    QCOMPARE(mx::userText(QStringLiteral("big buck bunny")), QString::fromUtf8("«big buck bunny»"));
    // a mark inside is doubled, a new line inside is a space: never an end of the piece, never a new log line
    QCOMPARE(mx::userText(QString::fromUtf8("a»b«c")), QString::fromUtf8("«a»»b««c»"));
    QCOMPARE(mx::userText(QStringLiteral("one\ntwo\r\tthree")), QString::fromUtf8("«one two  three»"));
    QCOMPARE(mx::userText(QStringList{QStringLiteral("a"), QStringLiteral("b")}), QString::fromUtf8("«a», «b»"));
    QCOMPARE(mx::withoutUserTextMarks(mx::userText(QStringLiteral("x y"))), QStringLiteral("x y"));
}

// invented searches and names made of words the program itself writes: unmarked they would be kept
void TstLogPrivacy::markedTextIsReplaced_data()
{
    QTest::addColumn<QString>("line");
    QTest::addColumn<QString>("secret");
    QTest::newRow("noquote") << "d7 searching by size+name: %1 size 7340032 on 3 network(s)" << "complete torrent searching file";
    QTest::newRow("quoted") << "hash link published for seeded file \"%1\" : btih 0a1b2c3d" << "seeded file complete";
    QTest::newRow("in the middle") << "upload of %1 stopped: no longer shared" << "shared upload stopped";
    QTest::newRow("at the start") << "%1 connected, 12 peers" << "Connected Peers";
    QTest::newRow("invented") << "chat: %1 joined %2" << "Vorlinde Quastrel";
    QTest::newRow("quote inside") << "added \"%1\"" << "the \"complete\" file";
}

// a line written by 5.15 or older (no marks) in a log that a newer version sends: the words of the size+name search
void TstLogPrivacy::legacyNameSearchLine()
{
    const QString secret = QStringLiteral("complete torrent searching seeds");   // the program's own words, kept unmarked
    for (const QString &rest : {QStringLiteral(" size 7340032 on 3 network(s)"), QString()}) {
        const QString line = QStringLiteral("2026-12-11 20:18:53.218 I mx.engine: d7 searching by size+name: ") + secret + rest;
        const QString out = Scrubber().line(line);
        QVERIFY2(!out.contains(QLatin1String("complete")) && !out.contains(QLatin1String("seeds")), qPrintable(out));
        QVERIFY2(out.contains(QLatin1String("searching by size+name: <text ")), qPrintable(out));
    }
}

// [iss-10] a name that holds « or »: the window gets it back exactly, the report replaces it as one piece
void TstLogPrivacy::namesWithMarks()
{
    const QStringList names = {QString::fromUtf8("seeds » complete"), QString::fromUtf8("«torrent» searching"), QString::fromUtf8("»»quorvan««"),
                               QString::fromUtf8("«"), QString::fromUtf8("»"), QString::fromUtf8("a «b» c » d")};
    for (const QString &n : names) {
        const QString line = QStringLiteral("upload of %1 to %2 stopped: no longer shared").arg(mx::userText(n), mx::userText(QStringLiteral("zibble")));
        QCOMPARE(mx::withoutUserTextMarks(line), QStringLiteral("upload of %1 to zibble stopped: no longer shared").arg(n));
        const QString out = Scrubber().line(QStringLiteral("2026-12-12 10:00:00.000 I mx.net: ") + line);
        QCOMPARE(out, QStringLiteral("2026-12-12 10:00:00.000 I mx.net: upload of <text 1> to <text 2> stopped: no longer shared"));
    }
    // a real name with « » outside any mark (a window text) is left as it is
    QCOMPARE(mx::withoutUserTextMarks(QStringLiteral("plain")), QStringLiteral("plain"));
}

// [iss-10] a sentence of the program with values in it: only the values are marked
void TstLogPrivacy::valuesInSentences()
{
    const mx::Sentence s = mx::Sentence(QStringLiteral("Waiting for the network adapter \"%1\": %2 tries")).user(QStringLiteral("Quorvan Wi-Fi")).arg(3);
    QCOMPARE(s.shown(), QStringLiteral("Waiting for the network adapter \"Quorvan Wi-Fi\": 3 tries"));
    QCOMPARE(s.logged(), QString::fromUtf8("Waiting for the network adapter \"«Quorvan Wi-Fi»\": 3 tries"));
    QCOMPARE(mx::userValuesIn(QStringLiteral("no answer from 192.0.2.1 (Zorblat Box at 192.0.2.1)"), {QStringLiteral("192.0.2.1"), QStringLiteral("Zorblat Box")}),
             QString::fromUtf8("no answer from «192.0.2.1» («Zorblat Box» at «192.0.2.1»)"));
    // whole words only, a piece marked before stays as it is
    QCOMPARE(mx::userValuesIn(QString::fromUtf8("on onto «on» on"), {QStringLiteral("on")}), QString::fromUtf8("«on» onto «on» «on»"));
    QCOMPARE(mx::userValuesIn(QStringLiteral("text"), {QString(), QStringLiteral("x")}), QStringLiteral("text"));
    // [iss-13] a value holding "%1", "%2" or "%L3" is never filled by a later value (QString::arg chains did that:
    // "could not connect to Zorblat %2" got the reason inside the server's name)
    const mx::Sentence n = mx::Sentence(QStringLiteral("could not connect to %1: %2")).user(QStringLiteral("Zorblat %2 <b>%1</b>"))
                               .both(QStringLiteral("refused the login: \"%1 full\""), QStringLiteral("refused (logged)"));
    QCOMPARE(n.shown(), QStringLiteral("could not connect to Zorblat %2 <b>%1</b>: refused the login: \"%1 full\""));
    QCOMPARE(n.logged(), QString::fromUtf8("could not connect to «Zorblat %2 <b>%1</b>»: refused (logged)"));
    const mx::Sentence p = mx::Sentence(QStringLiteral("Off: the proxy is not reached through the adapter \"%1\" (%2)")).user(QStringLiteral("eth%2 %L3"))
                               .arg(QStringLiteral("no route"));
    QCOMPARE(p.shown(), QStringLiteral("Off: the proxy is not reached through the adapter \"eth%2 %L3\" (no route)"));
    // the order of the program's own places as QString::arg: the lowest first, every one of that number, %L as a number
    QCOMPARE(mx::Sentence(QStringLiteral("%2 %1 %1 %L3 %10")).arg(QStringLiteral("a%1")).arg(QStringLiteral("b")).arg(1234567).arg(QStringLiteral("t")).shown(),
             QStringLiteral("b a%1 a%1 ") + QLocale().toString(1234567) + QStringLiteral(" t"));
    mx::Sentence j = mx::Sentence(QStringLiteral("'%1' starts again from zero")).user(QStringLiteral("x%1.iso"));
    j += mx::Sentence(QStringLiteral(" Could not be removed: %1 (%2).")).user(QStringLiteral("/srv/%2")).arg(QStringLiteral("busy"));
    QCOMPARE(j.shown(), QStringLiteral("'x%1.iso' starts again from zero Could not be removed: /srv/%2 (busy)."));
}

// [iss-10] the kinds of line a problem report has (issue #37): searches, Kad, Gnutella, the web indexes, the
// diagnosis of a torrent, the port mapping verdict, the library scan, Verify File; written as the program writes
// them now, with invented values. Every value is replaced; the words and every number up to 7 digits stay; a
// longer number (an exact size says which file it is) is replaced as a number.
void TstLogPrivacy::reportSample()
{
    const QString t = QStringLiteral("2026-12-12 10:00:01.218 ");
    auto u = [](const char *v) { return mx::userText(QString::fromUtf8(v)); };
    const QStringList in = {
        t + QStringLiteral("I mx.search: search 44 \"%1\" \"%2\" on 6 networks").arg(u("zorblat quinvex"), u("")),
        t + QStringLiteral("I mx.engine: d0e737b1377923e1a searching by size+name: %1 size 734003200 (file 2 of the torrent) on 4 network(s)").arg(u("zorblat quinvex")),
        t + QStringLiteral("I mx.net: Kad: searching \"%1\" (keyword lookups %2)").arg(u("zorblat quinvex"), u("zorblat, quinvex")),
        t + QStringLiteral("I mx.net: Gnutella: search #43 \"%1\" sent to 3 ultrapeers").arg(u("zorblat quinvex")),
        t + QStringLiteral("I mx.web: search 43 \"%1\" on 7 indexes").arg(u("zorblat quinvex")),
        t + QStringLiteral("I mx.web: search 43 \"zibbleindex\" ok \"\" 0 hits 153 ms"),
        t + QStringLiteral("I mx.net: Gnutella: answered 9 queries with 0 results in the last 60 s"),
        t + QStringLiteral("I mx.diag: torrent %1 (a1b2c3d4): connected 0 (0 seeds), known 0, tried 0 (timed out 0, refused 0, handshake 0, banned 0, other 0), "
                           "choking us 0, DHT 360 nodes / 0 lookups / 0 peers, metadata yes, trackers: %2 error \"%3\"; Looking for peers: no tracker or DHT answer yet.")
                .arg(u("Quorvan Zibble 1080p"), u("tracker.zorblat.example"), u("quinvex refused")),
        t + QStringLiteral("I mx.diag: UPnP search on %1 %2: 6 of 6 searches sent").arg(u("Quorvan Wi-Fi"), u("192.0.2.20")),
        t + QStringLiteral("W mx.diag: port mapping failed for 12 ports: No router answered; UPnP: no UPnP router answered; NAT-PMP: no answer from %1. "
                           "Searched on: %2 (0 answers). Next search in 600 s.").arg(u("192.0.2.1"), u("Quorvan Wi-Fi 192.0.2.20")),
        t + QStringLiteral("I mx.library: scan done: 1327 files, 0 from cache, 0 to hash, 0 stale cache rows"),
        t + QStringLiteral("I mx.engine: d0e737b1377923e1a kept the block hashes of the checked file: 3015 x 1048576"),
        t + QStringLiteral("I mx.engine: d0e737b1377923e1a Verify File: Verified: the 1.1 MB of '%1' received so far are intact.").arg(u("Quorvan Zibble.mkv")),
        t + QStringLiteral("I mx.engine: d0e737b1377923e1a torrent complete: \"%1\" injected 0 pieces / 0 bytes from other networks").arg(u("/home/quorvan/Downloads/Zibble")),
        t + QStringLiteral("I mx.engine: d0e737b1377923e1a bytes by network: BitTorrent 734003200 bytes (100%)"),
        t + QStringLiteral("I default: octomx: download complete, said once: %1").arg(u("Quorvan Zibble.mkv")),
        t + QStringLiteral("I mx.net: eD2k: offered 1 file(s) to %1 (1289 total)").arg(u("Zorblat Server")),
        t + QStringLiteral("I mx.net: Gnutella: QRP table sent to %1: 65536 slots, 3797 filled, 2 messages").arg(u("198.51.100.7:6346")),
        t + QStringLiteral("I mx.net: Kad: source lookup for %1 done, 3 source(s), 13 nodes answered").arg(u("Quorvan Zibble.mkv")),
        t + QStringLiteral("I mx.net: Kad not started: Waiting for the network adapter \"%1\": OctoMX uses no other one").arg(u("Quorvan Wi-Fi")),
        t + QStringLiteral("I mx.overlay: I2P tracker: 0 OctoMX users"),
        t + QStringLiteral("W default: QIODevice::read (QFile, \"/home/quorvan/zibble.dat\"): device not open"),   // Qt's own words, unmarked
    };
    static const QStringList secrets = {QStringLiteral("zorblat"), QStringLiteral("quinvex"), QStringLiteral("Quorvan"), QStringLiteral("quorvan"),
                                        QStringLiteral("Zibble"), QStringLiteral("zibble"), QStringLiteral("192.0.2"), QStringLiteral("198.51.100")};
    static const QRegularExpression number(QStringLiteral("(?<![\\w.])\\d+(?![\\w.])"));
    auto numbers = [](const QString &l, int most) {
        QStringList n;
        const QString plain = QString(l).remove(QRegularExpression(QString::fromUtf8("«(?:[^«»]|««|»»)*»")))   // not the values
                                  .remove(QRegularExpression(QStringLiteral("<(?:text|name|link|mail|path|address|number) \\d+>")));
        for (auto it = number.globalMatch(plain.mid(24)); it.hasNext();) {
            const QString x = it.next().captured();
            if (x.size() <= most) n << x;
        }
        return n;
    };
    Scrubber sc;
    for (const QString &l : in) {
        const QString out = sc.line(l);
        qInfo("%s", qPrintable(out));
        for (const QString &w : secrets) QVERIFY2(!out.contains(w), qPrintable(out));
        const QString unmarked = QString(out).remove(QString::fromUtf8("«»"));   // an empty value may stay
        QVERIFY2(!unmarked.contains(QChar(u'«')) && !unmarked.contains(QChar(u'»')), qPrintable(out));
        QCOMPARE(numbers(out, 7), numbers(l, 7));
        if (l.contains(QLatin1String("734003200"))) QVERIFY2(out.contains(QLatin1String("<number ")), qPrintable(out));
    }
}

void TstLogPrivacy::markedTextIsReplaced()
{
    QFETCH(QString, line);
    QFETCH(QString, secret);
    const QString written = QString(line).replace(QLatin1String("%1"), mx::userText(secret)).replace(QLatin1String("%2"), mx::userText(secret));
    for (const QString &prefix : {QString(), QStringLiteral("2026-12-11 20:18:53.218 I mx.engine: ")}) {
        const QString out = Scrubber().line(prefix + written);
        QVERIFY2(leak(out, prefix + line, secret).isEmpty(), qPrintable(out));
        QVERIFY2(out.contains(QLatin1String("<text ")), qPrintable(out));
    }
    // a line longer than the report keeps: the cut through a marked piece leaves nothing of it
    const QString longLine = QString(400, u'x') + QStringLiteral(" file ") + mx::userText(secret + QStringLiteral(" ") + QString(300, u'y'));
    const QString cut = Scrubber().message(longLine);
    QVERIFY2(leak(cut, QStringLiteral(" file "), secret).isEmpty(), qPrintable(cut));
}

void TstLogPrivacy::everyArgumentIsKnown()
{
    QStringList problems;
    const QHash<QString, QSet<QString>> known = knownArguments(&problems);
    const QList<Statement> all = logStatements();
    QVERIFY2(all.size() > 400, qPrintable(QStringLiteral("only %1 log lines found in %2").arg(all.size()).arg(sourceDir())));
    QMap<QString, QStringList> unknown;   // file -> expressions
    QHash<QString, QSet<QString>> used;
    int markedArgs = 0;
    for (const Statement &s : all) {
        for (const QList<Piece> &arg : s.args) {
            for (const Piece &p : arg) {
                if (p.kind == Piece::Marked) ++markedArgs;
                if (p.kind != Piece::Other || plainlySafe(p.text)) continue;
                if (known.value(s.file).contains(p.text)) {
                    used[s.file].insert(p.text);
                    continue;
                }
                if (!unknown[s.file].contains(p.text)) unknown[s.file] << p.text << QStringLiteral("%1: %2").arg(s.line).arg(s.source.left(160));
                problems << QStringLiteral("%1:%2: %3 in: %4").arg(s.file).arg(s.line).arg(p.text, s.source.left(200));
            }
        }
    }
    // entries that no longer stand in a log line: only told (the list should shrink with the code)
    int stale = 0;
    for (auto it = known.cbegin(); it != known.cend(); ++it)
        for (const QString &e : it.value())
            if (!used.value(it.key()).contains(e)) {
                ++stale;
                qInfo("no longer used: [%s] %s", qPrintable(it.key()), qPrintable(e));
            }
    if (stale) qInfo("%d entries of log_arguments.txt are no longer used", stale);
    qInfo("%d log lines, %d marked arguments", int(all.size()), markedArgs);
    const QString write = qEnvironmentVariable("MX_LOG_ARGS_WRITE");
    if (!write.isEmpty()) {
        QFile f(write);
        if (f.open(QIODevice::WriteOnly)) {
            for (auto it = unknown.cbegin(); it != unknown.cend(); ++it) {
                f.write("[" + it.key().toUtf8() + "]\n");
                for (qsizetype i = 0; i + 1 < it.value().size(); i += 2)
                    f.write("# " + it.value().at(i + 1).toUtf8() + "\n" + it.value().at(i).toUtf8() + "  # ?\n");
                f.write("\n");
            }
        }
    }
    if (!problems.isEmpty())
        QFAIL(qPrintable(QStringLiteral("%1 log arguments are neither marked with mx::userText() nor listed in log_arguments.txt:\n")
                             .arg(problems.size()) + problems.mid(0, 60).join(QLatin1Char('\n'))));
}

void TstLogPrivacy::everyMarkedLineIsReplaced()
{
    // invented: a search, a name made of words OctoMX writes in its own messages, a person, a path
    const QStringList secrets = {QStringLiteral("complete torrent searching seeds"), QStringLiteral("Quorbel Vintrask"),
                                 QStringLiteral("Mirelle_Ostgard77"), QStringLiteral("/home/brandlow/Quorbel Files/vintrask.iso")};
    int checked = 0;
    for (const Statement &s : logStatements()) {
        bool hasMark = false;
        for (const QList<Piece> &arg : s.args)
            for (const Piece &p : arg) hasMark = hasMark || p.kind == Piece::Marked;
        if (!hasMark) continue;
        for (const QString &secret : secrets) {
            const QString line = compose(s, secret);
            const QString out = Scrubber().line(QStringLiteral("2026-12-11 20:18:53.218 I mx.core: ") + line);
            const QString w = leak(out, compose(s, QString()), secret);
            QVERIFY2(w.isEmpty(), qPrintable(QStringLiteral("%1:%2: \"%3\" left in\n  %4\n  -> %5").arg(s.file).arg(s.line).arg(w, line, out)));
        }
        ++checked;
    }
    qInfo("%d log lines with marked arguments checked", checked);
    QVERIFY(checked > 50);
}

// [small-611] qInfo("... %s", x) reads x as UTF-8 (QString::vasprintf). qPrintable() gives the local 8 bit code page:
// UTF-8 on Linux and macOS, but on Windows the ANSI code page, where « and » are the single bytes 0xAB and 0xBB, not
// UTF-8: the log line got two replacement characters instead of the marks, and the problem report kept the name in
// clear. Every argument of a printf-like log line is UTF-8 (qUtf8Printable(), toUtf8()), never local 8 bit.
void TstLogPrivacy::printfArgumentsAreUtf8()
{
    static const QRegularExpression local(QStringLiteral(R"x(\b(?:qPrintable|toLocal8Bit|toLatin1)\s*\()x"));
    static const QRegularExpression localAnywhere(QStringLiteral(R"x(\b(?:qPrintable|toLocal8Bit)\s*\()x"));   // a const char * streamed is read as UTF-8 too
    QStringList problems;
    int printfLines = 0;
    for (const Statement &s : logStatements()) {
        if (!s.call.startsWith(QLatin1Char('q'))) continue;
        const qsizetype open = s.source.indexOf(QLatin1Char('('));
        const qsizetype close = scanTo(s.source, open + 1, QString());
        const QString inner = s.source.mid(open + 1, close - open - 1);
        const bool printf = splitTop(inner, QStringLiteral(",")).size() >= (s.call.startsWith(QLatin1String("qC")) ? 3 : 2);   // %s arguments
        printfLines += printf ? 1 : 0;
        if ((printf && local.match(blankLiterals(inner)).hasMatch()) || localAnywhere.match(blankLiterals(s.source)).hasMatch())
            problems << QStringLiteral("%1:%2: %3").arg(s.file).arg(s.line).arg(s.source.left(200));
    }
    qInfo("%d printf-like log lines", printfLines);
    QVERIFY(printfLines > 50);
    if (!problems.isEmpty())
        QFAIL(qPrintable(QStringLiteral("%1 log lines pass text in the local code page (qUtf8Printable() is the form for %s):\n")
                             .arg(problems.size()) + problems.join(QLatin1Char('\n'))));
}

// [small-611] a name in German, Russian and Japanese letters, logged as the program logs it, through Qt's printf form
// and through the stream form: the line has the name exactly between its marks, and the problem report leaves no
// letter of it. The same line made with the bytes that qPrintable() gave on Windows shows what happened before: the
// marks were gone and the name was not in the log as it is; where the code page has no « » the report kept its words.
void TstLogPrivacy::lettersOfOtherScripts()
{
    // invented names, each with words OctoMX writes in its own messages: unmarked, the report keeps such words
    const QStringList names = {QString::fromUtf8("Grüße aus Müllerstraße complete torrent searching seeds"),
                               QString::fromUtf8("Привет Зорблат complete torrent searching seeds"),
                               QString::fromUtf8("ゾルブラット の 写真集 complete torrent searching seeds"),
                               QString::fromUtf8("Zörblat Квинвекс 写真 complete torrent seeds")};
    static thread_local QStringList captured;
    const QtMessageHandler before = qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &m) { captured << m; });
    for (const QString &n : names) {
        qInfo("octomx: download complete, said once: %s", qUtf8Printable(mx::userText(n)));
        qInfo().noquote() << "octomx: download complete, said once:" << mx::userText(n);
        // what qPrintable() gave on Windows before: code page 1252 (here Latin-1: the same bytes for these letters and
        // marks), and a code page without « and » (932, 936, 949: "?" for each, as for every letter it lacks)
        qInfo("octomx: download complete, said once: %s", mx::userText(n).toLatin1().constData());
        QByteArray noMarks = mx::userText(n).toUtf8();
        for (char &c : noMarks)
            if (uchar(c) >= 0x80) c = '?';
        qInfo("octomx: download complete, said once: %s", noMarks.replace("??", "?").constData());
    }
    qInstallMessageHandler(before);
    QCOMPARE(captured.size(), names.size() * 4);
    static const QRegularExpression word(QStringLiteral("[\\w]{2,}"), QRegularExpression::UseUnicodePropertiesOption);
    const QString frame = QStringLiteral("2026-12-15 10:00:00.000 I default: octomx: download complete, said once: ");
    auto lettersLeft = [&frame](const QString &out, const QString &name) {
        QStringList left;
        for (auto it = word.globalMatch(name); it.hasNext();) {
            const QString w = it.next().captured();
            if (out.count(w) > frame.count(w)) left << w;   // more often than in the line around the name
        }
        return left;
    };
    const QString expected = QStringLiteral("2026-12-15 10:00:00.000 I default: octomx: download complete, said once: <text 1>");
    for (qsizetype i = 0; i < names.size(); ++i) {
        const QString &n = names.at(i);
        for (int form = 0; form < 2; ++form) {
            const QString line = captured.at(i * 4 + form);
            QCOMPARE(line, QStringLiteral("octomx: download complete, said once: ") + mx::userText(n));
            const QString out = Scrubber().line(QStringLiteral("2026-12-15 10:00:00.000 I default: ") + line);
            QVERIFY2(lettersLeft(out, n).isEmpty(), qUtf8Printable(out));
            QCOMPARE(out, expected);
        }
        // the old forms on Windows: no « » in the line and the name not as it is (with 1252 the marks and the umlauts
        // were replacement characters, which made the report replace the name by chance); without « and » in the code
        // page the report kept the words of the name that OctoMX also writes
        for (int form = 2; form < 4; ++form) {
            const QString old = captured.at(i * 4 + form);
            QVERIFY2(!old.contains(QChar(mx::kUserTextOpen)) && !old.contains(QChar(mx::kUserTextClose)) && !old.contains(n), qUtf8Printable(old));
        }
        const QString oldOut = Scrubber().line(QStringLiteral("2026-12-15 10:00:00.000 I default: ") + captured.at(i * 4 + 3));
        QVERIFY2(!lettersLeft(oldOut, n).isEmpty(), qUtf8Printable(oldOut));
    }
}

QTEST_GUILESS_MAIN(TstLogPrivacy)
#include "tst_log_privacy.moc"

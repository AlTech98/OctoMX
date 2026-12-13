// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-10] see mx/log_text.h
#include "mx/log_text.h"

#include <algorithm>
#include <cstdio>

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QLocale>
#include <QtCore/QMutex>
#include <QtCore/QSet>
#include <QtCore/QUrl>

namespace mx {

ShownTextCheck g_shownTextCheck = nullptr;

void setShownTextCheck(ShownTextCheck check) { g_shownTextCheck = check; }

// [lang-1] the capture of shown texts (mx/log_text.h)
namespace {
QString g_captureFile;
QMutex g_captureMutex;
QSet<QString> g_captured;
std::FILE *g_captureOut = nullptr;
struct CaptureFromEnvironment {
    CaptureFromEnvironment()
    {
        const QByteArray dir = qgetenv("MX_SHOWN_TEXT_CAPTURE");
        if (dir.isEmpty())
            return;
        QDir().mkpath(QString::fromLocal8Bit(dir));
        g_captureFile = QDir(QString::fromLocal8Bit(dir)).filePath(QString::number(QCoreApplication::applicationPid()) + QStringLiteral(".txt"));
        g_captureShown = true;
    }
};
} // namespace

bool g_captureShown = false;
static const CaptureFromEnvironment s_captureFromEnvironment;

namespace {
QString captureEscaped(const QString &t)
{
    return QString(t).replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('\n'), QStringLiteral("\\n"))
        .replace(QLatin1Char('\t'), QStringLiteral("\\t")).replace(QChar(1), QStringLiteral("\\1")).replace(QChar(2), QStringLiteral("\\2"));
}

void writeCaptureLine(const QString &line)
{
    QMutexLocker lock(&g_captureMutex);
    if (g_captured.contains(line) || g_captured.size() > 200000)
        return;
    g_captured.insert(line);
    if (!g_captureOut) {
        // [lang-1] review 3: <program>-<pid>.txt, so the test can say how many programs it read
        const QString exe = QCoreApplication::instance() ? QFileInfo(QCoreApplication::applicationFilePath()).completeBaseName() : QString();
        const QString file = exe.isEmpty() ? g_captureFile
                                           : QFileInfo(g_captureFile).absolutePath() + QLatin1Char('/') + exe + QLatin1Char('-')
                                                 + QFileInfo(g_captureFile).fileName();
        g_captureOut = std::fopen(QFile::encodeName(file).constData(), "a");
    }
    if (!g_captureOut)
        return;
    const QByteArray utf8 = line.toUtf8();
    std::fwrite(utf8.constData(), 1, size_t(utf8.size()), g_captureOut);
    std::fputc('\n', g_captureOut);
    std::fflush(g_captureOut);
}
} // namespace

void captureShownText(const QString &text, const char *sink)
{
    if (text.trimmed().isEmpty())
        return;
    writeCaptureLine(QString::fromLatin1(sink) + QLatin1Char('\t') + captureEscaped(text));
}

void captureShownPair(const QString &english, const QString &shownMarked, const QString &lang, const char *sink)
{
    if (english.trimmed().isEmpty())
        return;
    writeCaptureLine(QString::fromLatin1(sink) + QLatin1Char('\t') + lang + QLatin1Char('\t') + captureEscaped(english) + QLatin1Char('\t')
                     + captureEscaped(shownMarked));
}

QString userText(const QString &text)
{
    QString out;
    out.reserve(text.size() + 4);
    out += QChar(kUserTextOpen);
    for (const QChar c : text) {
        if (c == QChar(kUserTextOpen) || c == QChar(kUserTextClose)) {
            out += c;   // doubled: one mark alone ends the piece
            out += c;
        } else if (c.unicode() < 0x20 || c == QChar(0x2028) || c == QChar(0x2029)) {
            out += QLatin1Char(' ');   // a line break would start a new log line, outside the marks
        } else {
            out += c;
        }
    }
    out += QChar(kUserTextClose);
    return out;
}

QString userText(const QByteArray &utf8) { return userText(QString::fromUtf8(utf8)); }
QString userText(const char *utf8) { return userText(QString::fromUtf8(utf8)); }
QString userText(const std::string &utf8) { return userText(QString::fromStdString(utf8)); }
QString userText(const QUrl &url) { return userText(url.toString()); }

QString userText(const QStringList &list)
{
    QStringList out;
    out.reserve(list.size());
    for (const QString &s : list) out << userText(s);
    return out.join(QStringLiteral(", "));
}

QString withoutUserTextMarks(const QString &text)
{
    const QChar open(kUserTextOpen), close(kUserTextClose);
    QString out;
    out.reserve(text.size());
    bool inside = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (!inside) {
            if (c == open) inside = true;
            else out += c;
            continue;
        }
        if (c == open || c == close) {
            if (i + 1 < text.size() && text.at(i + 1) == c) {   // doubled: a character of the value
                out += c;
                ++i;
            } else if (c == close) {
                inside = false;
            } else {
                out += c;   // a single « inside: not written by userText(), kept
            }
            continue;
        }
        out += c;
    }
    return out;
}

QString userValuesIn(const QString &text, const QStringList &values)
{
    QStringList v;
    for (const QString &s : values)
        if (s.size() >= 2) v << s;
    v.removeDuplicates();
    std::sort(v.begin(), v.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
    if (v.isEmpty()) return text;
    const QChar open(kUserTextOpen), close(kUserTextClose);
    QString out;
    out.reserve(text.size() + 8);
    bool inside = false;
    for (qsizetype i = 0; i < text.size();) {
        const QChar c = text.at(i);
        if (inside) {   // a piece marked before: as it is
            out += c;
            if ((c == open || c == close) && i + 1 < text.size() && text.at(i + 1) == c) {
                out += c;
                i += 2;
                continue;
            }
            if (c == close) inside = false;
            ++i;
            continue;
        }
        if (c == open) {
            inside = true;
            out += c;
            ++i;
            continue;
        }
        bool done = false;
        if (i == 0 || !text.at(i - 1).isLetterOrNumber() || !text.at(i).isLetterOrNumber()) {
            for (const QString &s : std::as_const(v)) {
                if (!QStringView(text).mid(i).startsWith(s)) continue;
                const qsizetype end = i + s.size();
                if (end < text.size() && text.at(end).isLetterOrNumber() && s.back().isLetterOrNumber()) continue;
                out += userText(s);
                i = end;
                done = true;
                break;
            }
        }
        if (done) continue;
        out += c;
        ++i;
    }
    return out;
}

QString userPathsIn(const QString &text)
{
    QStringList v;
    const QString program = QCoreApplication::instance() ? QCoreApplication::applicationDirPath() : QString();
    for (const QString &d : {QDir::homePath(), program}) {
        if (d.size() < 4) continue;   // "/" or "C:/": not a person's folder
        v << d << QDir::toNativeSeparators(d);
    }
    return userValuesIn(text, v);
}

// [iss-13] as QString::arg (every "%n" / "%Ln" with the lowest n, n of one or two digits), but only in the program's own
// text: the values put in before are skipped
void Sentence::Filled::fill(const QString &value, const QString *localized)
{
    struct Place { qsizetype at, len; bool l; };
    QList<Place> places;
    int lowest = 100;
    qsizetype v = 0;   // the next value range at or after i
    for (qsizetype i = 0; i < text.size(); ++i) {
        while (v < values.size() && values[v].first + values[v].second <= i) ++v;
        if (v < values.size() && i >= values[v].first) {
            i = values[v].first + values[v].second - 1;
            continue;
        }
        if (text.at(i) != QLatin1Char('%')) continue;
        qsizetype j = i + 1;
        const bool l = j < text.size() && text.at(j) == QLatin1Char('L');
        if (l) ++j;
        if (j >= text.size() || !text.at(j).isDigit() || text.at(j).digitValue() < 0) continue;
        int n = text.at(j).digitValue();
        ++j;
        if (j < text.size() && text.at(j).isDigit() && text.at(j).digitValue() >= 0) n = n * 10 + text.at(j++).digitValue();
        if (n < lowest) { lowest = n; places.clear(); }
        if (n == lowest) places.append({i, j - i, l});
    }
    // from the end, so that the earlier positions stay valid
    for (qsizetype k = places.size() - 1; k >= 0; --k) {
        const Place &p = places[k];
        const QString &put = p.l && localized ? *localized : value;
        text.replace(p.at, p.len, put);
        const qsizetype shift = put.size() - p.len;
        for (auto &r : values) if (r.first > p.at) r.first += shift;
        values.append({p.at, put.size()});
    }
    std::sort(values.begin(), values.end());
}

void Sentence::Filled::append(const Filled &other)
{
    const qsizetype base = text.size();
    text += other.text;
    for (const auto &r : other.values) values.append({base + r.first, r.second});
}

Sentence &Sentence::arg(const QString &programText)
{
    m_shown.fill(programText);
    m_logged.fill(programText);
    m_typed.ours(programText);
    return *this;
}

// [lang-1] review 3: a sentence or a typed text of ours in it, filled in one pass like the rest (its own values are a
// value here: never searched for a %n again)
Sentence &Sentence::arg(const Sentence &inner)
{
    m_shown.fill(inner.m_shown.text);
    m_logged.fill(inner.m_logged.text);
    m_typed.arg(inner.m_typed);
    return *this;
}

Sentence &Sentence::arg(const TypedText &inner)
{
    const QString english = inner.english(), logged = inner.logged();
    m_shown.fill(english);
    m_logged.fill(logged);
    m_typed.arg(inner);
    return *this;
}

Sentence &Sentence::arg(qint64 n)
{
    const QString plain = QString::number(n), localized = QLocale().toString(n);
    m_shown.fill(plain, &localized);
    m_logged.fill(plain, &localized);
    m_typed.num(n);
    return *this;
}

Sentence &Sentence::user(const QString &value)
{
    m_shown.fill(value);
    m_logged.fill(userText(value));
    m_typed.user(value);
    return *this;
}

Sentence &Sentence::both(const QString &shown, const QString &logged)
{
    m_shown.fill(shown);
    m_logged.fill(logged);
    m_typed.ours(shown);
    return *this;
}

Sentence &Sentence::operator+=(const Sentence &other)
{
    m_shown.append(other.m_shown);
    m_logged.append(other.m_logged);
    m_typed = TypedText::untyped(m_shown.text);   // pieced together: read as a whole
    return *this;
}

Sentence &Sentence::operator+=(const QString &programText)
{
    m_shown.text += programText;
    m_logged.text += programText;
    m_typed = TypedText::untyped(m_shown.text);
    return *this;
}

} // namespace mx

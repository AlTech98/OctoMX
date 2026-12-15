// SPDX-License-Identifier: GPL-3.0-or-later
// [crash-1] see mx/problem_report.h
#include "mx/problem_report.h"
#include "mx/net_policy.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtCore/QSysInfo>
#include <QtCore/QUrlQuery>

#include <algorithm>

#include "log_words.h"
#include "mx/log_text.h"
#include "mx/services.h"
#include "mx/settings_keys.h"

namespace mx::report {

const char *const kLogHeading = "--- Last log lines ---";

namespace {

constexpr int kLogLines = 200;
constexpr int kMaxLineLength = 600;

QRegularExpression re(const char *pattern)
{
    return QRegularExpression(QString::fromLatin1(pattern), QRegularExpression::UseUnicodePropertiesOption);
}

// a word the program itself writes, a short number or measure, or several of them joined
bool ownWord(const QString &token)
{
    static const QSet<QString> words = [] {
        const QStringList l = QString::fromLatin1(kLogWords).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QSet<QString> s(l.begin(), l.end());
        for (int n = 0; n <= int(LastNet); ++n) s.insert(netName(Net(n)));
        for (const char *w : {"eD2k", "ed2k", "Ed2k", "IPv4", "IPv6", "TLSv1", "MX", "I", "a", "s"}) s.insert(QLatin1String(w));   // [iss-10] "s": "network(s)"
        return s;
    }();
    static const QRegularExpression number = re("^\\d{1,7}(ms|s|KB|MB|GB|x|px|th)?$");
    if (token.isEmpty()) return true;
    for (const QString &part : token.split(QLatin1Char('-')))
        if (!part.isEmpty() && !words.contains(part) && !number.match(part).hasMatch()) return false;
    return true;
}

// settings whose name alone says that the value is private: not listed at all
bool privateSetting(const SettingDef &d)
{
    static const QRegularExpression privateWord = re("password|token|screenname|username|proxyuser|login|userhash|installid");
    return d.type == SettingType::Path || d.type == SettingType::Bytes || d.type == SettingType::Map
        || d.key.startsWith(QLatin1String("internal/")) || privateWord.match(d.key.toLower()).hasMatch();
}

QString stateName(ConnState s)
{
    switch (s) {
    case ConnState::Disabled: return QStringLiteral("off");
    case ConnState::Disconnected: return QStringLiteral("not connected");
    case ConnState::Connecting: return QStringLiteral("connecting");
    case ConnState::Connected: return QStringLiteral("connected");
    case ConnState::Error: return QStringLiteral("error");
    }
    return QString();
}

QStringList tailOf(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    constexpr qint64 most = 512 * 1024;
    const bool cut = f.size() > most;
    if (cut) f.seek(f.size() - most);
    QStringList l = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    if (cut && !l.isEmpty()) l.removeFirst();
    return l;
}

} // namespace

// ------------------------------------------------------------------ log lines

Scrubber::Scrubber(const QStringList &known)
{
    for (const QString &k : known)
        if (k.trimmed().size() >= 3) m_known << k.trimmed();
    m_known.removeDuplicates();
    std::sort(m_known.begin(), m_known.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
}

QString Scrubber::placeholder(const QString &kind, const QString &original)
{
    int &n = m_numbers[kind + QLatin1Char(' ') + original.toCaseFolded()];
    if (!n) n = int(m_numbers.size());
    return QStringLiteral("<%1 %2>").arg(kind).arg(n);
}

QString Scrubber::message(const QString &input)
{
    struct Piece { QString text; QString kind; bool marked = false; };   // kind empty = kept as it is; marked: «...»
    QList<Piece> pieces;
    QString t = input.left(kMaxLineLength);
    const bool cut = input.size() > t.size();
    // [iss-10] a line of 5.15 or older, before user text was marked, whose words of a file name went into a report
    // in clear: the words between "searching by size+name:" and its size are marked here
    static const QRegularExpression legacyNameSearch = re("(searching by size\\+name: )(?!\xAB)(.*?)( size \\d|$)");
    if (const QRegularExpressionMatch lm = legacyNameSearch.match(t); lm.hasMatch() && lm.capturedLength(2) > 0)
        t.replace(lm.capturedStart(2), lm.capturedLength(2), userText(lm.captured(2)));

    // 1. names OctoMX knows: their places, so that the rest of the line is still read as a whole
    QString marked = t;                               // a known name = the same number of private-use characters
    const QChar mark(0xE000);
    for (const QString &k : std::as_const(m_known)) {
        for (qsizetype i = 0; (i = marked.indexOf(k, i, Qt::CaseInsensitive)) >= 0; i += k.size()) {
            const bool left = i > 0 && marked.at(i - 1).isLetterOrNumber();
            const bool right = i + k.size() < marked.size() && marked.at(i + k.size()).isLetterOrNumber();
            if (!left && !right)
                marked.replace(i, k.size(), QString(k.size(), mark));
        }
    }

    // 2. what has a form of its own; everything else is read word by word (the last group)
    static const QRegularExpression parts = re(
        "(?<name>\\x{E000}+)"
        // [iss-10] «...»: user text marked where the line was written (mx/log_text.h), « and » of the value doubled,
        // also when the line is cut in it
        "|(?<text>\xAB(?:[^\xAB\xBB]|\xAB\xAB|\xBB\xBB)*(?:\xBB|$)|\"(?:[^\"\\\\]|\\\\.)*(?:\"|$)|(?<![\\w])'[^']+'(?!\\w))"
        "|(?<link>ed2k://\\|.*\\|/?|\\b[A-Za-z][A-Za-z0-9+.-]*://\\S+|\\b(?:magnet|urn|mailto):\\S+|\\bwww\\.\\S+)"
        "|(?<mail>[\\w.+-]+@[\\w.-]+)"
        "|(?<path>\\b[A-Za-z]:[\\\\/]\\S*|\\\\\\\\\\S+|(?<![\\w.%)])~?/[^\\s/]\\S*|\\b[\\w.-]+(?:[\\\\/][\\w.-]+){2,})"
        "|(?<address>\\[?(?<![\\w:])(?:[0-9A-Fa-f]{0,4}:){2,7}[0-9A-Fa-f]{0,4}(?:%\\w+)?(?:\\]:\\d+|\\])?(?![\\w:])"
        "|\\b\\d{1,3}(?:\\.\\d{1,3}){3}(?::\\d+)?\\b|\\b[\\w-]+(?:\\.[\\w-]+)+:\\d+\\b)"
        "|(?<number>\\b\\d{1,3}(?:[.,' ]\\d{3}){2,}\\b|\\b\\d{8,}\\b)"   // an exact size says which file it is
        // [iss-10] kept: a count, a time, a port, a block size (up to 7 digits), and a download's id (random)
        "|(?<small>(?<![\\w.])\\d{1,7}(?:[.,]\\d{1,3})?(?![\\w.]|,\\d)|\\bd[0-9a-f]{16}\\b)"
        "|(?<word>[\\w\\x{80}-\\x{10FFFF}][\\w\\x{80}-\\x{10FFFF}.@'\x60-]*)");
    static const QStringList kinds = {QStringLiteral("name"), QStringLiteral("text"), QStringLiteral("link"), QStringLiteral("mail"),
                                      QStringLiteral("path"), QStringLiteral("address"), QStringLiteral("number")};
    qsizetype at = 0;
    auto keep = [&pieces](const QString &s) {
        if (s.isEmpty()) return;
        if (!pieces.isEmpty() && pieces.last().kind.isEmpty()) pieces.last().text += s;
        else pieces << Piece{s, QString()};
    };
    for (auto it = parts.globalMatch(marked); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        keep(t.mid(at, m.capturedStart() - at));
        at = m.capturedEnd();
        const QString original = t.mid(m.capturedStart(), m.capturedLength());
        QString kind;
        for (const QString &k : kinds)
            if (m.capturedLength(k) > 0) { kind = k; break; }
        if (kind.isEmpty() && m.capturedLength(QStringLiteral("small")) > 0) {
            keep(original);
            continue;
        }
        if (kind.isEmpty()) {
            QString word = original;
            while (word.size() > 1 && QStringLiteral(".'-").contains(word.back())) word.chop(1);
            if (ownWord(word)) { keep(word); at = m.capturedStart() + word.size(); continue; }
            pieces << Piece{word, QStringLiteral("text")};
            at = m.capturedStart() + word.size();
            continue;
        }
        if (kind == QLatin1String("text") && (original == QString::fromUtf8("\u00AB\u00BB") || original == QString::fromUtf8("\"\u00AB\u00BB\"")
                                                  || original == QLatin1String("\"\""))) {
            keep(original);   // [iss-10] an empty value
            continue;
        }
        // "BitTorrent": a name of a network or one word of the program in quotation marks
        if (kind == QLatin1String("text") && original.size() > 2 && original.startsWith(QLatin1Char('"'))) {
            const QString inner = original.mid(1, original.size() - 2);
            if (!inner.contains(QLatin1Char(' ')) && ownWord(inner) && netName(netFromName(inner)) == inner) { keep(original); continue; }
        }
        // [iss-10] a marked value, also in quotation marks ("«...»", '«...»')
        const bool markedValue = kind == QLatin1String("text") && (original.startsWith(QChar(0xAB))
                                     || (original.size() > 3 && original.at(1) == QChar(0xAB) && original.at(original.size() - 2) == QChar(0xBB)));
        pieces << Piece{original, kind, markedValue};
    }
    keep(t.mid(at));

    // 3. own words between two replaced ones belong to the same name ("<..> the file of the <..>"); [iss-10] not a
    // piece marked where the line was written: it holds its whole value, the words beside it are the program's
    const QString text = QStringLiteral("text"), path = QStringLiteral("path"), name = QStringLiteral("name");
    auto joins = [&](const Piece &p) { return !p.marked && (p.kind == text || p.kind == path || p.kind == name); };
    for (qsizetype i = 0; i + 1 < pieces.size();) {
        const bool direct = joins(pieces[i]) && joins(pieces[i + 1]);
        bool through = false;
        if (!direct && i + 2 < pieces.size() && joins(pieces[i]) && pieces[i + 1].kind.isEmpty() && joins(pieces[i + 2]))
            through = !pieces[i + 1].text.contains(QLatin1String(": "));
        if (!direct && !through) { ++i; continue; }
        pieces[i].text += pieces[i + 1].text;
        if (through) pieces[i].text += pieces[i + 2].text;
        pieces.remove(i + 1, through ? 2 : 1);
    }

    QString out;
    for (const Piece &p : std::as_const(pieces)) out += p.kind.isEmpty() ? p.text : placeholder(p.kind, p.text);
    if (cut) out += QStringLiteral(" ...");
    return out;
}

QString Scrubber::line(const QString &logLine)
{
    static const QRegularExpression form = re("^(\\d{4}-\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d\\.\\d{3} [A-Z?] (?:mx\\.[a-z0-9]+|default|qt(?:\\.[a-z0-9]+)*): )(.*)$");
    const QRegularExpressionMatch m = form.match(logLine.trimmed());
    return m.hasMatch() ? m.captured(1) + message(m.captured(2)) : message(logLine.trimmed());
}

QStringList lastLogLines(const QString &profileDir, int count, const QDateTime &before)
{
    const QDir logs(QDir(profileDir).filePath(QStringLiteral("logs")));
    QStringList l = tailOf(logs.filePath(QStringLiteral("octomx.log")));
    if (before.isValid()) {
        const QString limit = before.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
        auto later = [&limit](const QString &s) { return s.size() > limit.size() && s.at(4) == QLatin1Char('-') && s.left(limit.size()) > limit; };
        l.erase(std::find_if(l.begin(), l.end(), later), l.end());
    }
    if (l.size() < count) l = tailOf(logs.filePath(QStringLiteral("octomx.1.log"))) + l;
    return l.mid(qMax(qsizetype(0), l.size() - count));
}

QStringList knownNames(Core *core)
{
    QStringList l;
    auto add = [&l](const QString &s) {
        l << s;
        const QString base = QFileInfo(s).completeBaseName();
        if (base.size() >= 5) l << base;
    };
    auto user = [&l](const UserRef &u) { l << u.name << u.id << u.address; };
    for (const QList<TransferInfo> &list : {core->transfers()->downloads(), core->transfers()->uploads()}) {
        for (const TransferInfo &t : list) {
            add(t.name);
            l << t.savePath;
            if (t.files.size() <= 200)
                for (const BundleFile &f : t.files) {
                    add(f.path);
                    if (const QString n = QDir::toNativeSeparators(f.path); n != f.path) add(n);   // as the log has it on Windows
                }
            user(t.peer);
            for (const TransferSource &s : t.sources) user(s.user);
        }
    }
    l << core->search()->history();
    for (const HotlistEntry &h : core->users()->hotlist()) user(h.user);
    for (const UserRef &u : core->users()->ignored()) user(u);
    for (const SharedFolder &f : core->library()->folders()) l << f.path;
    l << core->settings()->s(keys::soulseek::UserName) << core->settings()->s(keys::soulseek::Password);   // [slsk-1]
    l << core->network()->screenName() << core->profileDir() << QDir::homePath() << QDir::home().dirName() << QSysInfo::machineHostName();
    return l;
}

QString logText(Core *core, const QDateTime &before)
{
    Scrubber scrub(knownNames(core));
    QString out = QLatin1String(kLogHeading) + QStringLiteral("\n(names, paths, addresses, searches and links are replaced)\n");
    for (const QString &l : lastLogLines(core->profileDir(), kLogLines, before)) out += scrub.line(l) + QLatin1Char('\n');
    return out;
}

// ------------------------------------------------------------------ the other parts

QString crashText(const QString &crashFile)
{
    static const QRegularExpression known = re(
        "^(OctoMX crash file \\d+"
        "|version: [\\d.]{1,20}"
        "|build: [a-z]{1,10}-[a-z0-9_]{1,12} [0-9a-f-]{0,64}"
        "|system: [\\w .,()+~/:-]{1,200}"
        "|qt: [\\d.]{1,20}"
        "|time: [\\d: -]{19} UTC \\(\\d{1,12}\\)"
        "|uptime: \\d{1,12} s"
        "|reason: [A-Za-z0-9 ,()+]{1,120}"
        "|exception type: [\\w.+\\[\\]-]{1,100}"
        "|thread: (main|other)( [\\w.+-]{1,20})?"
        "|stack:|end"
        "|\\(this part of the report failed\\)"
        "|[ \\d]\\d[ ~] (unknown|[\\w.+\\[\\]-]{1,60} \\+0x[0-9a-f]{1,16}))$");
    QString out;
    const QStringList lines = crashFile.left(64 * 1024).split(QLatin1Char('\n'));
    for (const QString &l : lines) {
        const QString s = l.endsWith(QLatin1Char('\r')) ? l.chopped(1) : l;
        if (known.match(s).hasMatch()) out += s + QLatin1Char('\n');
    }
    return out;
}

QString networksText(const NetworkService *network)
{
    QString out;
    for (const NetworkStatus &s : network->networks()) {
        out += netName(s.net) + QStringLiteral(": ") + stateName(s.state);
        if (s.state == ConnState::Connected || s.state == ConnState::Connecting)
            out += QStringLiteral(", %1 peers%2").arg(s.peers).arg(s.firewalled ? QStringLiteral(", no incoming connections") : QString());
        out += QLatin1Char('\n');
    }
    return out;
}

QString settingsText(const Settings *settings)
{
    QString out;
    int colours = 0;
    for (const SettingDef &d : settingsSchema()) {
        if (d.key.endsWith(QLatin1Char('*')) || d.hidden || privateSetting(d)) continue;
        const QVariant v = settings->value(d.key);
        if (v == settings->defaultValue(d.key)) continue;
        if (d.type == SettingType::Color) { ++colours; continue; }
        const bool told = d.type == SettingType::Bool || d.type == SettingType::Int || d.type == SettingType::Double || d.type == SettingType::Enum
            || d.key.startsWith(QLatin1String("ui/font"));
        const bool port = d.key.endsWith(QLatin1String("port"), Qt::CaseInsensitive);
        out += d.key + (told && !port ? QStringLiteral(" = ") + v.toString().left(60) : QStringLiteral(" (changed)")) + QLatin1Char('\n');
    }
    if (colours) out += QStringLiteral("colours: %1 changed\n").arg(colours);
    return out.isEmpty() ? QStringLiteral("none\n") : out;
}

QString text(Core *core, const QString &crashFile, bool uncleanStop)
{
    QString out = QStringLiteral("OctoMX problem report\n\nWhat happened, and what were you doing?\n\n\n--- Program ---\n");
    out += QStringLiteral("OctoMX %1, Qt %2\n%3, %4 %5, %6\n")
               .arg(QStringLiteral(MX_VERSION_FULL), QString::fromLatin1(qVersion()), QSysInfo::prettyProductName(), QSysInfo::kernelType(),
                    QSysInfo::kernelVersion(), QSysInfo::currentCpuArchitecture());
    // [iss-11] G-2 a test setting in the environment (a program value, not user text)
    if (const QString lo = mx::netpolicy::loopbackOnlyNotice(); !lo.isEmpty()) out += lo + QStringLiteral("\n");
    const QString crash = crashText(crashFile);
    if (!crash.isEmpty()) out += QStringLiteral("\n--- Last crash ---\n") + crash;
    else if (uncleanStop) out += QStringLiteral("\n--- Last stop ---\nOctoMX was not closed properly and left no crash file (it was ended from outside, the computer stopped, or the system ended it at once).\n");
    // [iss-11] what the last session wrote about itself every minute and when heavy work started
    const QString record = (uncleanStop || !crash.isEmpty()) ? core->lastStopRecord().trimmed() : QString();
    if (!record.isEmpty()) out += QStringLiteral("What it wrote about itself shortly before:\n") + record + QLatin1Char('\n');
    out += QStringLiteral("\n--- Networks now ---\n") + networksText(core->network());
    out += QStringLiteral("\n--- Changed settings ---\n") + settingsText(core->settings());
    return out;
}

QUrl issueUrl(bool crash)
{
    QUrl u(QStringLiteral("https://github.com/robtacconelli/OctoMX/issues/new"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("title"), crash ? QStringLiteral("OctoMX %1 stopped unexpectedly").arg(QStringLiteral(MX_VERSION_STRING))
                                                  : QStringLiteral("Problem with OctoMX %1").arg(QStringLiteral(MX_VERSION_STRING)));
    q.addQueryItem(QStringLiteral("body"), QStringLiteral("What happened, and what were you doing?\n\n\n"
                                                          "The report (in OctoMX press Copy, then paste it between the two lines):\n```\n\n```\n"));
    u.setQuery(q);
    return u;
}

} // namespace mx::report

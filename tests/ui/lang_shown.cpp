// SPDX-License-Identifier: GPL-3.0-or-later
// [lang-1] The translated screen. Review 3: what was really SHOWN. coreText() writes, for every text it shows,
// the English and what it showed with the parts shown as they are marked (mx/log_text.h captureShownPair:
// "sink<TAB>lang<TAB>english<TAB>marked"); in an English run it renders the same text in Italian through the same
// code (MX_SHOWN_CAPTURE_LANG). The engine's and the plugins' own capture lines (two fields) are put through
// the display path here, as before. A shown text is a finding when
//   - a part outside the kept spans still has an English word of our vocabulary (the words of our catalog the
//     language translates differently; a word the translation also uses, "download", "file", is not English),
//   - a kept span (a value shown as it is) holds two or more consecutive words of a catalog template's own
//     words, or is one exact text or counted noun of ours (our own text was taken for someone else's); the
//     counted texts (MX_TN, in their English for 1 and for many) and "<number> <noun>" count as templates here,
//   unless it is on the known list. Too few texts or test programs (an empty or partial capture) fail too.
//
//   mx_langshown --lang it [--known <file>] [--report <file>] [--min-texts N] [--min-programs N]
//                [--expect-all-flagged] [--list] <capture folder or file> ...
//
// --known   tests/ui/lang-shown-known.txt: lines "<regex on the English text><TAB><why it stays English>"
// --list    every checked text with its translation (to read by hand)
// --explain <text>  one text: its translation ([values shown as they are]) and every template that reads it
// --consume move the capture files read into <folder>/last
// --min-texts, --min-programs  the floor: fewer distinct texts, or fewer test programs (capture files are
//           named <program>-<pid>.txt), fail
// --expect-all-flagged  the self-test (tests/ui/lang-shown-selftest.txt): every line must be a finding
// --report-only  the findings go to the report and do not fail (round 5, the owner: network and engine messages
//           may stay English for 6.00); only an empty capture, or one under the floor, fails
// Exit code 1 when a finding is not on the known list or the capture is under the floor. The ctest
// lang_shown_italian (--report-only) runs it after every other test of the same ctest run (DEPENDS on all of them, so it comes
// last; --consume, so the next run reads only what that run showed).
#include <QtCore/QCommandLineParser>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QHash>
#include <QtCore/QFile>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtCore/QTextStream>
#include <QtWidgets/QApplication>

#include <cstdio>

#include "ui/kit/core_text.h"
#include "ui/kit/translation.h"

using namespace mx::ui;

namespace {

QString unescape(const QString &s)
{
    QString out;
    out.reserve(s.size());
    for (int i = 0; i < s.size(); ++i) {
        if (s.at(i) == QLatin1Char('\\') && i + 1 < s.size()) {
            const QChar c = s.at(++i);
            out += c == QLatin1Char('n') ? QChar(QLatin1Char('\n')) : c == QLatin1Char('t') ? QChar(QLatin1Char('\t'))
                 : c == QLatin1Char('1') ? QChar(1) : c == QLatin1Char('2') ? QChar(2) : c;
        } else {
            out += s.at(i);
        }
    }
    return out;
}

// the sinks that show texts of the program through coreText() / coreTextLines()
const QSet<QString> &programSinks()
{
    static const QSet<QString> s = {QStringLiteral("coreText"), QStringLiteral("transfer status"), QStringLiteral("transfer error"),
                                    QStringLiteral("transfer diagnosis"), QStringLiteral("download notice"),
                                    QStringLiteral("source status"), QStringLiteral("source name"), QStringLiteral("source connection"),
                                    QStringLiteral("network status"), QStringLiteral("i2p status")};
    return s;
}

QStringList wordsOf(const QString &s)
{
    static const QRegularExpression word(QStringLiteral("[A-Za-z][a-z]+(?:'[a-z]+)?"));
    QStringList out;
    QRegularExpressionMatchIterator it = word.globalMatch(s);
    while (it.hasNext())
        out << it.next().captured(0);
    return out;
}

// the parts shown as they are (between \x01 and \x02)
QStringList keptSpans(const QString &s)
{
    QStringList out;
    int depth = 0;
    QString cur;
    for (const QChar c : s) {
        if (c == QChar(1)) {
            if (depth++ == 0)
                cur.clear();
        } else if (c == QChar(2)) {
            if (depth > 0 && --depth == 0)
                out << cur;
        } else if (depth) {
            cur += c;
        }
    }
    return out;
}

QString withoutKept(const QString &s)
{
    QString out;
    int depth = 0;
    for (const QChar c : s) {
        if (c == QChar(1))
            ++depth;
        else if (c == QChar(2))
            depth = qMax(0, depth - 1);
        else if (!depth)
            out += c;
        else
            out += QLatin1Char(' ');
    }
    return out;
}

} // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QCommandLineParser p;
    const QCommandLineOption oLang(QStringLiteral("lang"), QStringLiteral("language"), QStringLiteral("code"), QStringLiteral("it"));
    const QCommandLineOption oKnown(QStringLiteral("known"), QStringLiteral("accepted findings"), QStringLiteral("file"));
    const QCommandLineOption oReport(QStringLiteral("report"), QStringLiteral("report file"), QStringLiteral("file"));
    const QCommandLineOption oList(QStringLiteral("list"), QStringLiteral("list every text"));
    const QCommandLineOption oExplain(QStringLiteral("explain"), QStringLiteral("one text: its translation and the templates that read it"),
                                      QStringLiteral("text"));
    const QCommandLineOption oConsume(QStringLiteral("consume"),
                                      QStringLiteral("move the capture files read into <folder>/last (the next run reads only new ones)"));
    const QCommandLineOption oMinTexts(QStringLiteral("min-texts"), QStringLiteral("fail below this many texts"), QStringLiteral("n"),
                                       QStringLiteral("1"));
    const QCommandLineOption oMinPrograms(QStringLiteral("min-programs"), QStringLiteral("fail below this many test programs"),
                                          QStringLiteral("n"), QStringLiteral("1"));
    const QCommandLineOption oExpectFlagged(QStringLiteral("expect-all-flagged"),
                                            QStringLiteral("self-test: succeed only when every text is a finding"));
    // [lang-1] round 5, the owner's decision (docs/briefs/lang-1-review3-owner.md): network and engine messages may
    // stay English for 6.00; the ctest writes the findings to the report and fails only on an empty capture
    const QCommandLineOption oReportOnly(QStringLiteral("report-only"),
                                         QStringLiteral("findings go to the report only; fail only when the capture is empty"));
    p.addOptions({oLang, oKnown, oReport, oList, oExplain, oConsume, oMinTexts, oMinPrograms, oExpectFlagged, oReportOnly});
    p.addPositionalArgument(QStringLiteral("capture"), QStringLiteral("capture folders or files"));
    p.process(app);
    translation::setForcedLanguage(p.value(oLang));
    translation::follow(nullptr);
    if (p.isSet(oExplain)) {
        const QString en = p.value(oExplain);
        std::printf("en:  %s\n%s: %s\n", qPrintable(en), qPrintable(translation::currentLanguage()),
                    qPrintable(QString(coretext::keptMarked(en)).replace(QChar(1), QStringLiteral("[")).replace(QChar(2), QStringLiteral("]"))));
        for (const QString &t : coretext::matchingTemplates(en))
            std::printf("     %-6s %s\n", qPrintable(coretext::placeKinds(t).isEmpty() ? QStringLiteral("o...") : coretext::placeKinds(t)), qPrintable(t));
        return 0;
    }

    // [plural-1] our English texts: the templates, and the counted ones (MX_TN), which left the templates when they
    // were made counted ("%1 of %2 connected" is "%n of %1 connected"; "%1 bytes" is the noun "%n byte(s)"), each in
    // its English for 1 and for many, and each counted noun after a number. Without them a kept "5 connected" or
    // "512 bytes" was no longer English of ours (lang-shown-selftest.txt)
    const QRegularExpression place(QStringLiteral("%(?:\\d|n)"));
    QStringList ours = coretext::templates();
    QStringList localTexts;
    for (const QString &t : std::as_const(ours)) {
        const QByteArray src = t.toUtf8();
        localTexts << QCoreApplication::translate("CoreText", src.constData());
    }
    static const int someCounts[] = {0, 1, 2, 3, 5, 11, 21, 22, 25, 101, 1000};   // every plural form of every language
    for (const coretext::CountedText &c : coretext::countedTexts()) {
        ours << c.one << c.numerus;
        const QByteArray src = c.numerus.toUtf8(), dis = c.disambiguation.toUtf8();
        for (const int n : someCounts)
            localTexts << QCoreApplication::translate("CoreText", src.constData(), dis.isEmpty() ? nullptr : dis.constData(), n);
    }
    const QStringList nounOnes = coretext::nouns(), nounMany = coretext::nounPlurals();
    for (int i = 0; i < nounOnes.size() && i < nounMany.size(); ++i) {
        ours << QStringLiteral("%n ") + nounOnes.at(i) << QStringLiteral("%n ") + nounMany.at(i);
        const QByteArray src = (QStringLiteral("%n ") + nounOnes.at(i) + QStringLiteral("(s)")).toUtf8();
        for (const int n : someCounts)
            localTexts << QCoreApplication::translate("CoreText", src.constData(), nullptr, n);
    }

    // the vocabulary: words of our English texts the language does not use itself
    QSet<QString> english, local;
    for (const QString &t : std::as_const(ours))
        for (const QString &w : wordsOf(QString(t).remove(place)))
            english.insert(w.toLower());
    for (const QString &t : std::as_const(localTexts))
        for (const QString &w : wordsOf(QString(t).remove(place)))
            local.insert(w.toLower());
    QSet<QString> vocabulary = english - local;

    struct Known {
        QRegularExpression re;
        QString why;
        int hits = 0;
    };
    QList<Known> known;
    if (p.isSet(oKnown)) {
        QFile f(p.value(oKnown));
        if (!f.open(QIODevice::ReadOnly)) {
            std::fprintf(stderr, "mx_langshown: cannot read %s\n", qPrintable(p.value(oKnown)));
            return 2;
        }
        for (const QString &line : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'))) {
            if (line.trimmed().isEmpty() || line.startsWith(QLatin1Char('#')))
                continue;
            Known k;
            k.re = QRegularExpression(QStringLiteral("^(?:") + line.section(QLatin1Char('\t'), 0, 0) + QStringLiteral(")$"));
            k.why = line.section(QLatin1Char('\t'), 1);
            if (!k.re.isValid()) {
                std::fprintf(stderr, "mx_langshown: bad pattern %s\n", qPrintable(line));
                return 2;
            }
            known << k;
        }
    }

    // [lang-1] review 3, rule 2: our own word pairs (two words side by side in the literal part of a template of
    // ours) and our whole texts; a part shown as it is that holds one of them is English of ours left standing
    QSet<QString> pairs, wholes;
    for (const QString &t : std::as_const(ours)) {
        for (const QString &lit : t.split(place)) {
            const QStringList w = wordsOf(lit);
            for (int i = 0; i + 1 < w.size(); ++i)
                pairs.insert(w.at(i).toLower() + QLatin1Char(' ') + w.at(i + 1).toLower());
        }
        if (!t.contains(place))
            wholes.insert(t);
    }
    for (const QString &n : coretext::nouns())
        wholes.insert(n);
    struct ShapeOf {
        QString text, first, last;
        QRegularExpression rx;
    };
    QList<ShapeOf> shapes;
    for (const QString &t : std::as_const(ours)) {
        const QStringList lits = t.split(place);
        if (lits.size() < 2 || wordsOf(lits.join(QString())).isEmpty())
            continue;
        QStringList parts;
        for (const QString &l : lits)
            parts << QRegularExpression::escape(l);
        shapes << ShapeOf{t, lits.first(), lits.last(),
                          QRegularExpression(QStringLiteral("^") + parts.join(QStringLiteral("(.+)")) + QStringLiteral("$"))};
    }
    // a part kept as it is: our words in it
    auto oursInKept = [&](const QString &span) -> QString {
        const QStringList w = wordsOf(span);
        for (int i = 0; i + 1 < w.size(); ++i) {
            const QString pr = w.at(i).toLower() + QLatin1Char(' ') + w.at(i + 1).toLower();
            if (pairs.contains(pr))
                return QStringLiteral("\"") + pr + QStringLiteral("\" (words of ours)");
        }
        const QString t = span.trimmed();
        if (wholes.contains(t))
            return QStringLiteral("\"") + t + QStringLiteral("\" (a text of ours)");
        // every template of ours, also those made only typed (the reading of strings does not try those)
        for (const ShapeOf &sh : std::as_const(shapes))
            if (t.startsWith(sh.first) && t.endsWith(sh.last) && sh.rx.match(t).hasMatch())
                return QStringLiteral("\"") + t + QStringLiteral("\" (read whole by \"") + sh.text + QStringLiteral("\")");
        return QString();
    };

    QStringList files;
    for (const QString &a : p.positionalArguments()) {
        const QFileInfo fi(a);
        if (fi.isDir())
            for (const QFileInfo &f : QDir(a).entryInfoList({QStringLiteral("*.txt")}, QDir::Files, QDir::Name))
                files << f.absoluteFilePath();
        else if (fi.exists())
            files << a;
    }
    if (p.isSet(oConsume)) {   // what this run reads is moved aside: a later run never reads an older build's texts
        QStringList moved;
        for (const QString &a : p.positionalArguments()) {
            if (!QFileInfo(a).isDir())
                continue;
            QDir last(QDir(a).filePath(QStringLiteral("last")));
            last.removeRecursively();
            QDir(a).mkpath(QStringLiteral("last"));
            for (const QString &f : std::as_const(files))
                if (QFileInfo(f).absolutePath() == QFileInfo(a).absoluteFilePath()) {
                    const QString to = last.filePath(QFileInfo(f).fileName());
                    if (QFile::rename(f, to))
                        moved << to;
                }
        }
        files.removeIf([](const QString &f) { return !QFileInfo::exists(f); });   // never remove while iterating
        files << moved;
    }
    // what was shown: "sink<TAB>lang<TAB>english<TAB>shown" (the interface, in the language of the test run or the
    // check language); an older line "sink<TAB>english" (a text a lower layer wrote) is read through the display path
    struct Shown {
        QString english, marked;
        bool read = false;   // no record of the screen: read here (the lower layers' sinks)
    };
    QHash<QString, Shown> texts;   // by english + marked
    QSet<QString> programs;
    int shownLines = 0, readLines = 0;
    const QString lang = translation::currentLanguage();
    for (const QString &file : std::as_const(files)) {
        QFile f(file);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        bool any = false;
        for (const QString &line : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'))) {
            const QStringList fields = line.split(QLatin1Char('\t'));
            if (fields.size() == 4) {
                if (fields.at(1) != lang)
                    continue;
                Shown s{unescape(fields.at(2)), unescape(fields.at(3)), false};
                // one line of a list is one text
                const QStringList en = s.english.split(QLatin1Char('\n')), mk = s.marked.split(QLatin1Char('\n'));
                for (int i = 0; i < mk.size(); ++i) {
                    if (mk.at(i).trimmed().isEmpty())
                        continue;
                    const Shown one{en.size() == mk.size() ? en.at(i) : s.english, mk.at(i), false};
                    texts.insert(one.english + QChar(0) + one.marked, one);
                }
                ++shownLines;
                any = true;
            } else if (fields.size() == 2 && programSinks().contains(fields.at(0))) {
                for (const QString &l : unescape(fields.at(1)).split(QLatin1Char('\n')))
                    if (!l.trimmed().isEmpty())
                        texts.insert(l + QChar(0), Shown{l, coretext::keptMarked(l), true});
                ++readLines;
                any = true;
            }
        }
        if (any) {
            const QString base = QFileInfo(file).completeBaseName();
            programs.insert(base.contains(QLatin1Char('-')) ? base.section(QLatin1Char('-'), 0, -2) : base);
        }
    }
    QList<Shown> sorted = texts.values();
    std::sort(sorted.begin(), sorted.end(), [](const Shown &a, const Shown &b) { return a.english < b.english || (a.english == b.english && a.marked < b.marked); });

    QString report;
    QTextStream out(&report);
    int findings = 0, unknown = 0;
    for (const Shown &t : std::as_const(sorted)) {
        const QString &en = t.english;
        const QString &marked = t.marked;
        QStringList left;
        for (const QString &w : wordsOf(withoutKept(marked)))
            if (vocabulary.contains(w.toLower()) && !left.contains(w))
                left << w;
        for (const QString &span : keptSpans(marked)) {
            const QString o = oursInKept(span);
            if (!o.isEmpty())
                left << QStringLiteral("kept ") + o;
        }
        const QString shown = QString(marked).remove(QChar(1)).remove(QChar(2));
        if (p.isSet(oList))
            out << (t.read ? "READ  " : "SHOWN ") << en << "\n   ->  " << shown << "\n";
        if (left.isEmpty())
            continue;
        ++findings;
        Known *k = nullptr;
        for (Known &c : known)
            if (c.re.match(en).hasMatch()) {
                k = &c;
                break;
            }
        const QString kept = QString(marked).replace(QChar(1), QStringLiteral("[")).replace(QChar(2), QStringLiteral("]"));
        if (k) {
            ++k->hits;
            out << "KNOWN    " << en << "\n         " << kept << "\n         (" << k->why << ")\n";
        } else {
            ++unknown;
            out << "ENGLISH  " << en << "\n         " << kept << "\n         " << left.join(QStringLiteral("; ")) << "\n";
        }
    }
    for (const Known &k : std::as_const(known))
        if (!k.hits)
            out << "UNUSED   " << k.re.pattern() << "\n";
    out.flush();
    const int minTexts = p.value(oMinTexts).toInt(), minPrograms = p.value(oMinPrograms).toInt();
    const bool tooFew = sorted.size() < minTexts || programs.size() < minPrograms;
    const QString summary = QStringLiteral("# lang %1: %2 texts (%3 lines as shown on the screen, %4 lines of the lower layers read here) "
                                           "from %5 test programs (%6 capture files), %7 still with English words of ours, "
                                           "%8 of them not on the known list%9")
                                .arg(translation::currentLanguage())
                                .arg(sorted.size())
                                .arg(shownLines)
                                .arg(readLines)
                                .arg(programs.size())
                                .arg(files.size())
                                .arg(findings)
                                .arg(unknown)
                                .arg(tooFew ? QStringLiteral("; FAILED: fewer than %1 texts or %2 programs (an empty or partial capture)")
                                                  .arg(minTexts).arg(minPrograms)
                                            : QString());
    if (p.isSet(oReport)) {
        QFile f(p.value(oReport));
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write((summary + QLatin1Char('\n') + report).toUtf8());
    } else {
        std::fputs(qPrintable(report), stdout);
    }
    std::printf("%s\n", qPrintable(summary));
    if (p.isSet(oReportOnly))
        return sorted.isEmpty() || tooFew ? 1 : 0;
    if (unknown) {
        // the first findings for the ctest log
        int shownCount = 0;
        for (const QString &l : report.split(QLatin1Char('\n')))
            if (l.startsWith(QLatin1String("ENGLISH")) && shownCount++ < 40)
                std::printf("%s\n", qPrintable(l));
    }
    if (p.isSet(oExpectFlagged))   // the self-test: every text of the capture must be a finding
        return findings == int(sorted.size()) && !sorted.isEmpty() ? 0 : 1;
    return unknown || tooFew ? 1 : 0;
}

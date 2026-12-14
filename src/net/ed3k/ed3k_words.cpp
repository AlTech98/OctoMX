// SPDX-License-Identifier: GPL-3.0-or-later
#include "ed3k_words.h"

#include <QtCore/QChar>
#include <atomic>

namespace mx::ed3k {

namespace {

bool isWordChar(char32_t c)
{
    switch (QChar::category(c)) {
    case QChar::Letter_Uppercase: case QChar::Letter_Lowercase: case QChar::Letter_Titlecase:
    case QChar::Letter_Modifier: case QChar::Letter_Other:
    case QChar::Mark_NonSpacing: case QChar::Mark_SpacingCombining: case QChar::Mark_Enclosing:
    case QChar::Number_DecimalDigit: case QChar::Number_Letter: case QChar::Number_Other:
        return true;
    default:
        return false;
    }
}

// scripts written without spaces: their runs become pairs of characters
bool isUnspaced(char32_t c)
{
    static const char32_t r[][2] = {{0x3005, 0x3007}, {0x3040, 0x30ff}, {0x31f0, 0x31ff}, {0x3400, 0x4dbf},
                                    {0x4e00, 0x9fff}, {0x20000, 0x323af}, {0x0e00, 0x0e7f}, {0x0e80, 0x0eff},
                                    {0x1780, 0x17ff}, {0x1000, 0x109f}, {0xa9e0, 0xa9ff}, {0xaa60, 0xaa7f}};
    for (const auto &x : r)
        if (c >= x[0] && c <= x[1]) return true;
    return false;
}

// Full case folding. Qt folds one character to one character; the characters with a longer folding are
// those whose upper case is longer than one character, U+1E9E and U+0130.
QString foldCase(const QString &s)
{
    QString out;
    for (uint c : s.toUcs4()) {
        const char32_t u = c;
        const QString one = QString::fromUcs4(&u, 1);
        const QString up = c < 0x80 ? one : one.toUpper();
        if (c == 0x1e9e) out += QLatin1String("ss");
        else if (c == 0x130) out += QStringLiteral("i\u0307");
        else if (up.size() > one.size()) out += up.toCaseFolded();
        else out += one.toCaseFolded();
    }
    return out;
}

void addWord(QStringList *out, const QList<uint> &w)
{
    if (w.isEmpty()) return;
    const QString s = QString::fromUcs4(reinterpret_cast<const char32_t *>(w.constData()), w.size());
    if (!out->contains(s)) out->append(s);
}

} // namespace

QString normaliseName(const QString &s)
{
    const QString n = foldCase(s.normalized(QString::NormalizationForm_KC)).normalized(QString::NormalizationForm_KC);
    QList<uint> out;
    for (uint c : n.toUcs4())
        if (QChar::category(char32_t(c)) != QChar::Other_Format) out.append(c);
    return QString::fromUcs4(reinterpret_cast<const char32_t *>(out.constData()), out.size());
}

QStringList splitWords(const QString &normalised)
{
    QStringList out;
    QList<uint> word, run;
    const auto endRun = [&] {
        if (run.size() == 1) addWord(&out, run);
        for (int i = 0; i + 1 < run.size(); ++i) addWord(&out, {run[i], run[i + 1]});
        run.clear();
    };
    for (uint c : normalised.toUcs4()) {
        const bool wc = isWordChar(char32_t(c));
        const bool un = wc && isUnspaced(char32_t(c));
        if (!un) endRun();
        if (!wc || un) { addWord(&out, word); word.clear(); }
        if (un) run.append(c);
        else if (wc) word.append(c);
    }
    endRun();
    addWord(&out, word);
    return out;
}

namespace { std::atomic<qint64> s_nameWordsCalls{0}; }
qint64 nameWordsCalls() { return s_nameWordsCalls.load(); }

NameWords nameWords(const QString &fileName)
{
    ++s_nameWordsCalls;
    NameWords r;
    const QString n = normaliseName(fileName);
    r.words = splitWords(n);
    const int dot = n.lastIndexOf(QLatin1Char('.'));
    if (dot >= 0) {
        const QList<uint> tail = n.mid(dot + 1).toUcs4();
        bool ok = !tail.isEmpty() && tail.size() <= 8;
        for (uint c : tail) ok = ok && QChar::isLetterOrNumber(char32_t(c));
        if (ok) r.ext = n.mid(dot + 1);
    }
    const QStringList extWords = r.ext.isEmpty() ? QStringList() : splitWords(r.ext);
    for (const QString &w : std::as_const(r.words))
        if (w.toUtf8().size() >= 2 && !extWords.contains(w)) r.keywords << w;
    return r;
}

QStringList publishKeywords(const QString &fileName, int max)
{
    const QStringList all = nameWords(fileName).keywords;
    QStringList out;
    for (const QString &w : all)
        if (w.toUtf8().size() >= 3) out << w;
    if (out.isEmpty()) out = all;
    return out.mid(0, max);
}

QString searchKeyword(const QString &text, QStringList *rest)
{
    const QStringList words = splitWords(normaliseName(text));
    QString best;
    for (const QString &w : words) {
        const auto n = w.toUtf8().size();
        if (n >= 2 && n > best.toUtf8().size()) best = w;
    }
    if (rest) {
        *rest = words;
        rest->removeAll(best);
    }
    return best;
}

} // namespace mx::ed3k

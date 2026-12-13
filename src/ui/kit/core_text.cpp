// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/kit/core_text.h"

#include "ui/kit/format.h"

#include <QtCore/QBitArray>
#include <QtCore/QCoreApplication>
#include <QtCore/QHash>
#include <QtCore/QLocale>
#include <QtCore/QMutex>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtCore/QTranslator>

#include <climits>

#include <algorithm>
#include <limits>

#include "mx/log_text.h"
#include "ui/kit/translation.h"

namespace mx::ui {

namespace {

struct CoreNoun {
    const char *numerus;    // "%n peer(s)"
    const char *singular;   // "peer"
    const char *plural;     // "peers"
};

// [plural-1] a counted sentence (MX_TN): its plural template is the source, `one` its English for 1
struct CoreCounted {
    struct {
        const char *numerus;          // "%n downloads are active"
        const char *disambiguation;   // [plural-2] "" or what tells two texts with the same English apart
    } key;
    const char *one;       // "%n download is active"
};

struct CorePlaces {
    const char *text;    // a template
    const char *kinds;   // per place, %1 first: t (a text of ours), n (number, size), e (ours or other), o (as it is)
};

#include "ui/kit/core_texts_gen.h"
#include "ui/kit/schema_texts_gen.h"

const char *const kCtx = "CoreText";
const char *const kSchemaCtx = "Settings";

// [lang-1] a template is literal pieces around groups; a slot is one place, or places side by side ("%1%2"),
// which cannot be told apart and count as one value of the weakest kind
struct Template {
    QString text;                  // English with %1 ... %9
    QStringList lits;              // literal pieces: before the first slot, between groups, after the last
    QList<QList<int>> groups;       // the place numbers of each slot
    QString kinds;                 // per place number (1-based index - 1): t, n, e or o (tools/lang/collect.py)
    int literal = 0;               // characters outside the places (the more, the more specific)
};

struct Tables {
    QHash<QString, QByteArray> exact;          // text without places -> its source (for translate())
    QList<Template> templates;                 // every template (typed texts)
    QList<Template> read;                      // the templates the reading of strings tries: not the typed-only ones
    QHash<QString, int> nounBySingular, nounByPlural;   // -> index in kCoreNouns
};

const Tables &tables()
{
    static const Tables t = [] {
        Tables out;
        static const QRegularExpression place(QStringLiteral("%(\\d)"));
        QHash<QString, QString> kinds;
        for (const CorePlaces &p : kCorePlaces)
            kinds.insert(QString::fromUtf8(p.text), QString::fromLatin1(p.kinds));
        for (const char *src : kCoreTexts) {
            const QString s = QString::fromUtf8(src);
            if (!s.contains(place)) {
                out.exact.insert(s, QByteArray(src));
                continue;
            }
            Template tp;
            tp.text = s;
            int pos = 0;
            QRegularExpressionMatchIterator it = place.globalMatch(s);
            while (it.hasNext()) {
                const QRegularExpressionMatch m = it.next();
                const QString lit = s.mid(pos, m.capturedStart() - pos);
                if (!tp.groups.isEmpty() && lit.isEmpty())
                    tp.groups.last() << m.captured(1).toInt();   // side by side with the one before
                else {
                    tp.lits << lit;
                    tp.groups << QList<int>{m.captured(1).toInt()};
                }
                tp.literal += int(lit.size());
                pos = m.capturedEnd();
            }
            tp.lits << s.mid(pos);
            tp.literal += int(tp.lits.last().size());
            tp.kinds = kinds.value(s);
            out.templates << tp;
        }
        // the most specific first
        std::stable_sort(out.templates.begin(), out.templates.end(),
                         [](const Template &a, const Template &b) { return a.literal > b.literal; });
        // [lang-1] review 3: a template only ever made typed (MX_TT) never reaches the reading as a string; trying
        // it there would only find readings that are not there ("Connecting to %1..." would make "the DHT" of
        // "Connecting to the DHT..." a value)
        QSet<QString> typedOnly;
        for (const char *s : kTypedOnly)
            typedOnly.insert(QString::fromUtf8(s));
        for (const Template &tp : std::as_const(out.templates))
            if (!typedOnly.contains(tp.text))
                out.read << tp;
        for (int i = 0; i < int(std::size(kCoreNouns)); ++i) {
            out.nounBySingular.insert(QString::fromUtf8(kCoreNouns[i].singular), i);
            out.nounByPlural.insert(QString::fromUtf8(kCoreNouns[i].plural), i);
        }
        return out;
    }();
    return t;
}

QMutex g_mutex;
QHash<QString, QString> g_cache;

// [lang-1] review 3: the capture of an English run records what the check language (MX_SHOWN_CAPTURE_LANG,
// default Italian) shows for the same text: the same code with that language's translation
thread_local const QTranslator *g_checkTr = nullptr;

QString tx(const char *ctx, const char *src, const char *dis = nullptr, int n = -1)
{
    if (g_checkTr) {
        QString t = g_checkTr->translate(ctx, src, dis, n);
        if (!t.isEmpty())
            return n >= 0 ? t.replace(QLatin1String("%n"), QString::number(n)) : t;
    }
    return QCoreApplication::translate(ctx, src, dis, n);
}

bool translating()
{
    return g_checkTr || translation::currentLanguage() != QLatin1String("en") || !translation::current().isEmpty();
}

// [lang-1] review 3: the values our formatters write ("12", "4.2", "12.3 MiB", "512 bytes", "2.5 KB/s", "60 %",
// "3:05", "45 s", "1.0 kB" of QLocale::formattedDataSize): every n place takes exactly these (mx/value_formats.h,
// tests/ui/tst_lang_values.cpp everyFormatterThroughEveryNPlace)
const QRegularExpression &valueForm()
{
    static const QRegularExpression rx(QStringLiteral(
        "^([-+]?\\d+)(?:\\.(\\d+))?(?:( ?)(B|KB|kB|MB|GB|TB|KiB|MiB|GiB|TiB|B/s|KB/s|kB/s|MB/s|GB/s|KiB/s|MiB/s|bytes|byte|%|s|ms|min|h|kbps|k|M))?$"));
    return rx;
}

const QRegularExpression &clockForm()
{
    static const QRegularExpression rx(QStringLiteral("^\\d+(?::\\d\\d){1,2}$"));
    return rx;
}

bool isTemplateText(const QString &t);
QString translateNoun(const QString &s);

// a value inside a text: a number with a decimal point gets the language's ("4.2 MB" -> "4,2 MB"), the unit the
// language's (the catalog's "%1 MiB", or the units of kit/format.cpp)
QString localValue(const QString &v)
{
    const QRegularExpressionMatch m = valueForm().match(v);
    if (!m.hasMatch())
        return v;
    QString num = m.captured(1);
    if (m.capturedLength(2))
        num += fmt::decimalPoint() + m.captured(2);
    if (!m.capturedLength(4))
        return num;
    QString unit = m.captured(4);
    if ((unit == QLatin1String("bytes") || unit == QLatin1String("byte")) && !m.capturedLength(2) && m.capturedLength(3)) {
        const QString counted = translateNoun(v);   // [plural-1] "512 bytes": the counted noun, in the language's form
        if (!counted.isEmpty())
            return counted;
    }
    if (unit.startsWith(QLatin1String("kB")))   // QLocale::formattedDataSize writes "kB": the same unit as our "KB"
        unit.replace(0, 1, QLatin1Char('K'));
    const QString tmpl = QStringLiteral("%1") + m.captured(3) + unit;
    if (isTemplateText(tmpl)) {
        const QByteArray src = tmpl.toUtf8();
        return tx(kCtx, src.constData()).replace(QLatin1String("%1"), num);
    }
    if (unit == QLatin1String("MB/s"))
        return tx("Format", "%1 MB/s", "speed in megabytes per second").arg(num);
    if (unit == QLatin1String("KB/s"))
        return tx("Format", "%1 KB/s", "speed in kilobytes per second").arg(num);
    static const char *const units[] = {"B", "KB", "MB", "GB", "TB"};
    static const char *const comments[] = {"unit: bytes", "unit: kilobytes (1024 bytes)", "unit: megabytes", "unit: gigabytes", "unit: terabytes"};
    for (int i = 0; i < 5; ++i)
        if (unit == QLatin1String(units[i]))
            return num + m.captured(3) + tx("Format", units[i], comments[i]);
    return num + m.captured(3) + unit;
}

QString translateNoun(const QString &s)
{
    static const QRegularExpression counted(QStringLiteral("^(-?\\d+) (.+)$"));
    const QRegularExpressionMatch m = counted.match(s);
    if (!m.hasMatch())
        return QString();
    const Tables &t = tables();
    const QString noun = m.captured(2);
    int i = t.nounByPlural.value(noun, -1);
    if (i < 0)
        i = t.nounBySingular.value(noun, -1);
    if (i < 0)
        return QString();
    // a count past int (a byte count, a total of a long session): the plural form of the largest int, the
    // digits as they were written
    bool ok = false;
    const int n = m.captured(1).toInt(&ok);
    if (ok)
        return tx(kCtx, kCoreNouns[i].numerus, nullptr, n);
    const QString big = QString::number(std::numeric_limits<int>::max());
    return tx(kCtx, kCoreNouns[i].numerus, nullptr, std::numeric_limits<int>::max()).replace(big, m.captured(1));
}

// e: one of our texts as a whole (the exact table) or a counted noun, nothing else
bool isExactOrNoun(const QString &s)
{
    return tables().exact.contains(s) || !translateNoun(s).isEmpty();
}

QString translateExactOrNoun(const QString &s)
{
    const Tables &t = tables();
    const auto ex = t.exact.constFind(s);
    if (ex != t.exact.constEnd())
        return tx(kCtx, ex.value().constData());
    const QString r = translateNoun(s);
    return r.isEmpty() ? s : r;
}

// n: a number the program wrote, exactly as our formatters write it (valueForm()); anything else in an n place is
// treated as a value of someone else. A number ends in a digit or its unit ("429," is no number: the comma
// belongs to the text around it)
bool numberLike(const QString &v)
{
    return valueForm().match(v).hasMatch() || clockForm().match(v).hasMatch();
}

constexpr int kMaxDepth = 24;  // [lang-1] a t place deeper than this is read as someone else's (long texts of ours nest that deep)
thread_local bool g_markKept = false;   // coretext::keptMarked(): values shown as they are between \x01 and \x02
constexpr int kMaxSplits = 256;

// [lang-1] review 3: the work one text may cost (about 20 ms, whatever its length). Counted in
// steps: a template tried, a place split, the characters a search goes over (/ 64), a reading kept (/ 16).
// When it is spent, the whole text is shown as it is, in English (coreText()); nothing is half read. The
// lines of coreTextLines() share one budget: the lines after it is spent stay English.
constexpr qint64 kWorkBudget = 80000;   // about 20 ms of CPU at most (build/lang/probe3: long-it.txt, cost-it.txt)
thread_local qint64 g_work = 0;
thread_local bool g_spent = false;

bool spend(qint64 n)
{
    g_work += n;
    if (g_work > kWorkBudget)
        g_spent = true;
    return g_spent;
}

// one way a template reads the whole text: the span [start, end) of each slot
struct Parse {
    const Template *tp = nullptr;
    QList<QPair<int, int>> spans;
    bool tooMany = false;   // more ways than kMaxSplits: one span for all its places, never a frame
};

QChar kindOf(const Template &tp, int place);
bool numberLike(const QString &v);

// an n place holds a number the program wrote: a reading that puts anything else there is no reading
bool fits(const QString &s, const Template &tp, int slot, int a, int b)
{
    const QList<int> &g = tp.groups.at(slot);
    return g.size() > 1 || kindOf(tp, g.first()) != QLatin1Char('n') || numberLike(s.mid(a, b - a));
}

void splits(const QString &s, const Template &tp, int slot, int pos, QList<QPair<int, int>> &spans, QList<Parse> &out, bool *overflow)
{
    if (out.size() >= kMaxSplits || g_spent) {
        *overflow = true;
        return;
    }
    const int lastEnd = int(s.size() - tp.lits.last().size());
    if (slot == tp.groups.size() - 1) {
        if (lastEnd < pos || !fits(s, tp, slot, pos, lastEnd))
            return;
        spans << qMakePair(pos, lastEnd);
        out << Parse{&tp, spans, false};
        spans.removeLast();
        return;
    }
    const QString &lit = tp.lits.at(slot + 1);
    for (qsizetype k = s.indexOf(lit, pos); k >= 0 && k + lit.size() <= lastEnd; k = s.indexOf(lit, k + 1)) {
        if (spend(1 + (k - pos) / 64)) {
            *overflow = true;
            return;
        }
        if (!fits(s, tp, slot, pos, int(k)))
            continue;
        spans << qMakePair(pos, int(k));
        splits(s, tp, slot + 1, int(k + lit.size()), spans, out, overflow);
        spans.removeLast();
        if (*overflow)
            return;
    }
}

// every template and every way it reads the whole text
QList<Parse> parsesOf(const QString &s)
{
    QList<Parse> out;
    if (spend(int(tables().read.size()) / 8 + s.size() / 64))
        return out;
    for (const Template &tp : tables().read) {
        if (s.size() < tp.literal || !s.startsWith(tp.lits.first()) || !s.endsWith(tp.lits.last()))
            continue;
        QList<QPair<int, int>> spans;
        QList<Parse> mine;
        bool over = false;
        splits(s, tp, 0, int(tp.lits.first().size()), spans, mine, &over);
        if (over)
            mine = {Parse{&tp, {qMakePair(int(tp.lits.first().size()), int(s.size() - tp.lits.last().size()))}, true}};
        out += mine;
    }
    return out;
}

QChar kindOf(const Template &tp, int place)
{
    return place - 1 < tp.kinds.size() ? tp.kinds.at(place - 1) : QLatin1Char('o');
}

using Memo = QHash<QString, QBitArray>;

QBitArray opaqueOf(const QString &s, int depth, Memo &memo);

// the characters a parse reads as a value of someone else (o; an e that is not one of our texts as a whole;
// an n that is no number; places side by side; and inside a t place, what the text there reads so)
void markParse(const QString &s, const Parse &p, int depth, Memo &memo, QBitArray &mask)
{
    if (p.tooMany) {   // read too many ways: its values are someone else's unless all are texts of ours or numbers
        bool foreign = false;
        for (const QList<int> &g : p.tp->groups)
            for (int place : g)
                foreign = foreign || (kindOf(*p.tp, place) != QLatin1Char('t') && kindOf(*p.tp, place) != QLatin1Char('n'));
        if (foreign)
            mask.fill(true, p.spans.first().first, p.spans.first().second);
        return;
    }
    for (int i = 0; i < p.spans.size(); ++i) {
        const int a = p.spans.at(i).first, b = p.spans.at(i).second;
        if (a >= b)
            continue;
        const QList<int> &places = p.tp->groups.at(i);
        const QChar k = places.size() > 1 ? QLatin1Char('o') : kindOf(*p.tp, places.first());
        const QString v = s.mid(a, b - a);
        bool opaque = false;
        if (k == QLatin1Char('t')) {
            // the code put a text of ours here: what that text reads as someone else's (nothing, when it is
            // not in the catalog: a network name, a text of ours made elsewhere)
            if (depth >= kMaxDepth) {
                opaque = true;
            } else {
                const QBitArray sub = opaqueOf(v, depth + 1, memo);
                for (int j = 0; j < sub.size(); ++j)
                    if (sub.testBit(j))
                        mask.setBit(a + j);
            }
        } else if (k == QLatin1Char('e')) {
            opaque = !isExactOrNoun(v);
        } else if (k == QLatin1Char('n')) {
            opaque = !numberLike(v);
        } else {
            opaque = true;
        }
        if (opaque)
            mask.fill(true, a, b);
    }
}

// [lang-1] the characters of a text that SOME reading of it takes for a value of someone else: no template,
// no exact text and no counted noun may translate them (a text none of ours explains is all such)
QBitArray opaqueOf(const QString &s, int depth, Memo &memo)
{
    const auto hit = memo.constFind(s);
    if (hit != memo.constEnd())
        return hit.value();
    QBitArray mask(int(s.size()));
    if (spend(1 + s.size() / 16)) {
        mask.fill(true);
        return mask;
    }
    for (const Parse &p : parsesOf(s))
        markParse(s, p, depth, memo, mask);
    memo.insert(s, mask);
    return mask;
}

bool anyBit(const QBitArray &m, int a, int b)
{
    for (int i = a; i < b; ++i)
        if (m.testBit(i))
            return true;
    return false;
}

QBitArray slice(const QBitArray &m, int a, int b)
{
    QBitArray out(b - a);
    for (int i = a; i < b; ++i)
        if (m.testBit(i))
            out.setBit(i - a);
    return out;
}

// [lang-1] the rule (docs/status/lang-1.md): a piece of the text is translated only when EVERY reading of the
// whole text (every template that matches it, each way it matches, the exact table, a counted noun) takes that
// piece for text of ours. A value of someone else is therefore never translated, whatever it holds: the
// template that really made the text always matches and reads it as such. The frame (whose own words are
// translated) is the reading with the most words of its own whose words are all free of such values; a value
// in it is translated (t), looked up whole (e) or given the local decimal mark (n) only where it is free too.
struct Done {
    QString text;
    int covered = 0;   // characters of the English text that are words or values of ours, translated
};
using DoneMemo = QHash<QString, Done>;

Done translateText(const QString &s, const QBitArray &outer, int depth, Memo &memo, DoneMemo &done);

// the text through one frame: its own words translated, its values as their kinds say
Done throughFrame(const QString &s, const Parse &p, const QBitArray &mask, int depth, Memo &memo, DoneMemo &done)
{
    Done r;
    r.covered = p.tp->literal;
    QHash<int, QString> values;
    for (int i = 0; i < p.spans.size(); ++i) {
        const int a = p.spans.at(i).first, b = p.spans.at(i).second;
        const int place = p.tp->groups.at(i).first();
        const QChar k = kindOf(*p.tp, place);
        const QString v = s.mid(a, b - a);
        const bool free = !anyBit(mask, a, b);
        QString out = v;
        if (k == QLatin1Char('t')) {
            const Done d = translateText(v, slice(mask, a, b), depth + 1, memo, done);
            out = d.text;
            r.covered += d.covered;
        } else if (k == QLatin1Char('e') && free && isExactOrNoun(v)) {
            out = translateExactOrNoun(v);
            r.covered += int(v.size());
        } else if (k == QLatin1Char('n') && free) {
            out = localValue(v);
            r.covered += int(v.size());
        }
        if (g_markKept && k != QLatin1Char('t') && out == v && !v.isEmpty())
            out = QChar(1) + v + QChar(2);
        values.insert(place, out);
    }
    const QByteArray src = p.tp->text.toUtf8();
    const QString tr = tx(kCtx, src.constData());
    // the places of the translation, in one pass (a value may itself contain "%1")
    r.text.reserve(tr.size() + 32);
    for (int i = 0; i < tr.size(); ++i) {
        if (tr.at(i) == QLatin1Char('%') && i + 1 < tr.size() && tr.at(i + 1).isDigit() && values.contains(tr.at(i + 1).digitValue())) {
            r.text += values.value(tr.at(i + 1).digitValue());
            ++i;
        } else {
            r.text += tr.at(i);
        }
    }
    return r;
}

// [lang-1] review 2. A piece of the text is translated only when EVERY reading of the whole text (every
// template that matches it, each way it matches, the exact table, a counted noun) takes that piece for text
// of ours. A value of someone else is therefore never translated, whatever it holds: the template that
// really made the text always matches and reads it as such. Among the readings whose own words are all free
// of such values, the frame is the one that leaves the least English (the most characters translated), then
// the one with the most words of its own; a value in it is translated (t), looked up whole (e) or given the
// local decimal mark (n) only where it is free too.
Done translateText(const QString &s, const QBitArray &outer, int depth, Memo &memo, DoneMemo &done)
{
    if (s.isEmpty() || depth > kMaxDepth || g_spent)
        return Done{s, 0};
    QBitArray mask = opaqueOf(s, depth, memo);
    if (outer.size() == mask.size())
        mask |= outer;
    QString key = s;
    key += QChar(0);
    key += QString::number(depth);
    for (int i = 0; i < mask.size(); ++i)
        key += mask.testBit(i) ? QLatin1Char('1') : QLatin1Char('0');
    const auto known = done.constFind(key);
    if (known != done.constEnd())
        return known.value();
    if (spend(1 + key.size() / 16))
        return Done{s, 0};
    const bool clean = !anyBit(mask, 0, int(s.size()));
    Done best{s, 0};
    if (clean && isExactOrNoun(s)) {
        best = Done{translateExactOrNoun(s), int(s.size())};
        done.insert(key, best);
        return best;
    }
    const QList<Parse> parses = parsesOf(s);
    int bestLiteral = -1;
    for (const Parse &p : std::as_const(parses)) {
        bool usable = !p.tooMany;
        int pos = 0;
        for (int i = 0; i < p.spans.size() && usable; ++i) {
            if (p.tp->groups.at(i).size() > 1)
                usable = false;   // places side by side: no frame
            else if (anyBit(mask, pos, p.spans.at(i).first))
                usable = false;   // a word of the frame lies in a value of someone else
            pos = p.spans.at(i).second;
        }
        if (!usable || anyBit(mask, pos, int(s.size())))
            continue;
        const Done d = throughFrame(s, p, mask, depth, memo, done);
        if (d.covered > best.covered || (d.covered == best.covered && p.tp->literal > bestLiteral)) {
            best = d;
            bestLiteral = p.tp->literal;
        }
    }
    done.insert(key, best);
    return best;
}

// what the screen shows for a text (values shown as they are marked): in the language shown, or in an English run
// in the check language, so every test run records what an Italian screen shows
template <typename F>
void captureShown(const QString &english, F marked, const char *sink)
{
    if (english.trimmed().isEmpty())
        return;
    QString lang = translation::currentLanguage();
    if (lang != QLatin1String("en") || !translation::current().isEmpty()) {
        mx::captureShownPair(english, marked(), lang, sink);
        return;
    }
    static QTranslator *check = [] {
        const QByteArray env = qgetenv("MX_SHOWN_CAPTURE_LANG");
        return translation::shippedTranslator(env.isEmpty() ? QStringLiteral("it") : QString::fromLatin1(env));
    }();
    if (!check)
        return;
    lang = qEnvironmentVariableIsEmpty("MX_SHOWN_CAPTURE_LANG") ? QStringLiteral("it") : qEnvironmentVariable("MX_SHOWN_CAPTURE_LANG");
    g_checkTr = check;
    const QString m = marked();
    g_checkTr = nullptr;
    mx::captureShownPair(english, m, lang, sink);
}

// [lang-1] review 3: the translations kept, at most 16 MiB (a text and its translation, UTF-16, and the hash's
// own share); over it the cache starts again
constexpr qint64 kCacheBytes = 16 * 1024 * 1024;
qint64 g_cacheBytes = 0;

qint64 entryBytes(const QString &k, const QString &v) { return 2 * (k.size() + v.size()) + 96; }

// the reading rule over one text, within the budget left (resetBudget: a budget of its own)
QString readText(const QString &english, bool resetBudget)
{
    if (english.isEmpty() || !translating())
        return english;
    {
        QMutexLocker lock(&g_mutex);
        const auto it = g_cache.constFind(english);
        if (it != g_cache.constEnd())
            return it.value();
    }
    if (resetBudget) {
        g_work = 0;
        g_spent = false;
    }
    if (g_spent)
        return english;
    Memo memo;
    DoneMemo done;
    QString r = translateText(english, QBitArray(), 0, memo, done).text;
    if (g_spent)
        r = english;   // nothing half read: the whole text as it is
    const qint64 bytes = entryBytes(english, r);
    QMutexLocker lock(&g_mutex);
    if (bytes > kCacheBytes / 64)
        return r;   // a text this long is not kept
    if (g_cacheBytes + bytes > kCacheBytes) {
        g_cache.clear();
        g_cacheBytes = 0;
    }
    if (!g_cache.contains(english)) {
        g_cache.insert(english, r);
        g_cacheBytes += bytes;
    }
    return r;
}

// ---- typed texts (mx/typed_text.h): the template translated, each value as its kind says

QSet<QString> templateSet()
{
    QSet<QString> out;
    for (const Template &tp : tables().templates)
        out.insert(tp.text);
    return out;
}

bool isTemplateText(const QString &t)
{
    static const QSet<QString> set = templateSet();
    return set.contains(t);
}

QList<int> placesOf(const QString &t)
{
    QList<int> out;
    for (qsizetype i = 0; i + 1 < t.size(); ++i)
        if (t.at(i) == QLatin1Char('%') && t.at(i + 1) >= QLatin1Char('1') && t.at(i + 1) <= QLatin1Char('9')) {
            const int p = t.at(i + 1).digitValue();
            if (!out.contains(p))
                out << p;
        }
    std::sort(out.begin(), out.end());
    return out;
}

QString kept(const QString &v)
{
    return g_markKept && !v.isEmpty() ? QChar(1) + v + QChar(2) : v;
}

QString renderNode(const TypedNode &n, int depth);

QString renderValue(const TypedValue &v, int depth)
{
    switch (v.kind) {
    case 't': return v.node && depth < 64 ? renderNode(*v.node, depth + 1) : kept(v.text);
    case 'n': return numberLike(v.text) ? localValue(v.text) : kept(v.text);
    case 'e': return isExactOrNoun(v.text) ? translateExactOrNoun(v.text) : kept(v.text);
    case 'r': return g_markKept ? coretext::keptMarked(v.text) : readText(v.text, false);
    default: return kept(v.text);
    }
}

// the places of a translated template in one pass (a value that holds "%1" stays as it is)
QString fillPlaces(const QString &tr, const QHash<int, QString> &values)
{
    QString r;
    r.reserve(tr.size() + 32);
    for (qsizetype i = 0; i < tr.size(); ++i) {
        if (tr.at(i) == QLatin1Char('%') && i + 1 < tr.size() && tr.at(i + 1).isDigit() && values.contains(tr.at(i + 1).digitValue())) {
            r += values.value(tr.at(i + 1).digitValue());
            ++i;
        } else {
            r += tr.at(i);
        }
    }
    return r;
}

QString renderNode(const TypedNode &n, int depth)
{
    switch (n.type) {
    case TypedNode::Type::Outside:
        return kept(n.english);
    case TypedNode::Type::Untyped:
        return g_markKept ? coretext::keptMarked(n.english) : readText(n.english, false);
    case TypedNode::Type::Noun: {
        const Tables &t = tables();
        const int i = t.nounBySingular.value(n.text, -1);
        if (i < 0)
            return kept(n.english);
        if (n.n >= INT_MIN && n.n <= INT_MAX)
            return tx(kCtx, kCoreNouns[i].numerus, nullptr, int(n.n));
        // past int: the plural form of the largest int, the count as it is
        return tx(kCtx, kCoreNouns[i].numerus, nullptr, INT_MAX).replace(QString::number(INT_MAX), QString::number(n.n));
    }
    case TypedNode::Type::Template:
        break;
    }
    if (n.counted) {
        // [plural-1] the language's form for the count; past int, the form of a number with the same last
        // six digits (what the plural rules read), the count written as it is
        const int c = n.n >= 0 && n.n <= INT_MAX ? int(n.n) : n.n < 0 ? -1 : int(1000000 + n.n % 1000000);
        QString tr = tx(kCtx, n.text.toUtf8().constData(), n.disambiguation, c);
        if (c != n.n)
            tr.replace(QString::number(c), QString::number(n.n));
        const QList<int> places = placesOf(n.text);
        QHash<int, QString> values;
        for (qsizetype i = 0; i < n.values.size() && i < places.size(); ++i)
            values.insert(places.at(i), renderValue(n.values.at(i), depth));
        return fillPlaces(tr, values);
    }
    const QList<int> places = placesOf(n.text);
    QHash<int, QString> values;
    for (qsizetype i = 0; i < n.values.size() && i < places.size(); ++i)
        values.insert(places.at(i), renderValue(n.values.at(i), depth));
    const QString tr = isTemplateText(n.text) || tables().exact.contains(n.text)
                           ? tx(kCtx, n.text.toUtf8().constData())
                           : n.text;
    return fillPlaces(tr, values);
}

QString renderTyped(const TypedText &t)
{
    if (t.isNull() || !translating())
        return t.english();
    g_work = 0;
    g_spent = false;
    return renderNode(*t.node(), 0);
}

} // namespace

QString coreText(const QString &english)
{
    const QString r = readText(english, true);
    if (mx::g_captureShown)
        captureShown(english, [&] { return coretext::keptMarked(english); }, "coreText");
    return r;
}

QString coreText(const TypedText &typed)
{
    const QString r = renderTyped(typed);
    if (mx::g_captureShown)
        captureShown(typed.english(), [&] { return coretext::keptMarked(typed); }, "coreText typed");
    return r;
}

QString coreText(const ShownText &shown)
{
    const TypedText t = shown.typed();
    return t.isNull() ? coreText(static_cast<const QString &>(shown)) : coreText(t);
}

QString coreTextLines(const QString &english)
{
    if (english.isEmpty() || !translating())
        return english;
    QStringList lines = english.split(QLatin1Char('\n'));
    g_work = 0;
    g_spent = false;
    for (QString &l : lines) {
        const QString r = readText(l, false);
        if (mx::g_captureShown)
            captureShown(l, [&] { return coretext::keptMarked(l); }, "coreText");
        l = r;
    }
    return lines.join(QLatin1Char('\n'));
}

QString coreTextLines(const ShownText &shown)
{
    const TypedText t = shown.typed();
    return t.isNull() ? coreTextLines(static_cast<const QString &>(shown)) : coreText(t);
}

QStringList coreTexts(const QStringList &english)
{
    QStringList out;
    out.reserve(english.size());
    for (const QString &s : english)
        out << coreText(s);
    return out;
}

QString settingText(const QString &english)
{
    if (english.isEmpty() || !translating())
        return english;
    const QByteArray src = english.toUtf8();
    const QString r = QCoreApplication::translate(kSchemaCtx, src.constData());
    return r;
}

namespace coretext {

QStringList templates()
{
    QStringList out;
    for (const char *s : kCoreTexts)
        out << QString::fromUtf8(s);
    return out;
}

QStringList nouns()
{
    QStringList out;
    for (const CoreNoun &n : kCoreNouns)
        out << QString::fromUtf8(n.singular);
    return out;
}

QStringList matchingTemplates(const QString &english)
{
    QStringList out;
    for (const Parse &p : parsesOf(english))
        if (out.isEmpty() || out.last() != p.tp->text)
            out << p.tp->text;
    return out;
}

QList<CountedText> countedTexts()
{
    QList<CountedText> out;
    for (const CoreCounted &c : kCoreCounted)
        if (*c.key.numerus)
            out << CountedText{QString::fromUtf8(c.key.numerus), QString::fromUtf8(c.key.disambiguation), QString::fromUtf8(c.one)};
    return out;
}

QStringList nounPlurals()
{
    QStringList out;
    for (const CoreNoun &n : kCoreNouns)
        out << QString::fromUtf8(n.plural);
    return out;
}

QString placeKinds(const QString &english)
{
    for (const CorePlaces &p : kCorePlaces)
        if (english == QString::fromUtf8(p.text))
            return QString::fromLatin1(p.kinds);
    return QString();
}

bool typedOnly(const QString &english)
{
    for (const char *s : kTypedOnly)
        if (english == QString::fromUtf8(s))
            return true;
    return false;
}

QStringList schemaTexts()
{
    QStringList out;
    for (const char *s : kSchemaTexts)
        out << QString::fromUtf8(s);
    return out;
}

QString keptMarked(const QString &english)
{
    const bool was = g_markKept;
    g_markKept = true;
    Memo memo;
    DoneMemo done;
    g_work = 0;
    g_spent = false;
    QString r = translating() ? translateText(english, QBitArray(), 0, memo, done).text : english;
    if (g_spent)
        r = QChar(1) + english + QChar(2);
    g_markKept = was;
    return r;
}

void clearCache()
{
    QMutexLocker lock(&g_mutex);
    g_cache.clear();
    g_cacheBytes = 0;
}

QString keptMarked(const TypedText &typed)
{
    const bool was = g_markKept;
    g_markKept = true;
    const QString r = renderTyped(typed);
    g_markKept = was;
    return r;
}

qint64 cacheBytes()
{
    QMutexLocker lock(&g_mutex);
    return g_cacheBytes;
}

bool lastTextOverBudget()
{
    return g_spent;
}

} // namespace coretext

} // namespace mx::ui

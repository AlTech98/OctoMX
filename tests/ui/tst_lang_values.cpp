// SPDX-License-Identifier: GPL-3.0-or-later
// [lang-1] review 3 (1c): the n places of the lower layers' texts take exactly what our formatters write. Every
// formatter of mx/value_formats.h, over its whole range (each unit step and its edges), goes through every n
// place of the catalog (src/ui/kit/core_texts_gen.h), in every shipped language and in each number format
// (MX_DIGIT_GROUPING: the system's, "dot" = decimal comma, "comma" = decimal point), typed (MX_TT, as the lower
// layers build their texts now) and as a plain string (the reading rule, for the texts that are not typed yet).
// A value counts as taken when it is not shown as someone else's (no kept span holds it), its decimal mark is the
// format's and its unit the language's.
#include <QtCore/QRegularExpression>
#include <QtTest/QtTest>
#include <algorithm>
#include <functional>

#include "core/search_hygiene.h"
#include "mx/typed_text.h"
#include "mx/types.h"
#include "mx/value_formats.h"
#include "ui/kit/core_text.h"
#include "ui/kit/format.h"
#include "ui/kit/translation.h"

using namespace mx;
using namespace mx::ui;

namespace {

struct Formatter {
    const char *name;
    std::function<QString(qint64)> format;
};

QList<Formatter> formatters()
{
    return {
        {"engine humanBytes", engine::valueFormatBytes},
        {"engine rateText", engine::valueFormatRate},
        {"stream humanBytes", stream::valueFormatBytes},
        {"hygiene mib", hygiene::valueFormatMib},
        {"diag kbs", diag::valueFormatKbs},
        {"library humanSize", valueFormatLibrarySize},
        {"rats shortCount", ovl::valueFormatShortCount},
        {"overlay humanSize", ovl::humanSize},
        {"ed2k formatBytes", ed2k::formatBytes},
        {"slsk speedText", [](qint64 v) { return slsk::speedText(quint32(qBound(qint64(0), v, qint64(0xffffffffLL)))); }},
        {"count", [](qint64 v) { return QString::number(v); }},
        {"percent", [](qint64 v) { return QStringLiteral("%1 %").arg(v % 101); }},
        {"seconds", [](qint64 v) { return QStringLiteral("%1 s").arg(v % 3600); }},
    };
}

// each unit step of the formatters and its edges: bytes, KB, MB, GB, TB; 1, 9.9, 10 of each
QList<qint64> values()
{
    QList<qint64> out = {0, 1, 2, 9, 10, 99, 100, 512, 999, 1000, 1023};
    for (qint64 unit : {qint64(1024), qint64(1) << 20, qint64(1) << 30, qint64(1) << 40}) {
        for (double f : {1.0, 1.05, 1.5, 9.94, 9.96, 10.0, 99.5, 512.0, 999.4, 1000.0, 1023.9})
            out << qint64(unit * f);
        out << unit - 1 << unit + 1;
    }
    out << 999999 << 1000000 << 1050000 << 12345678 << 2147483647LL << 4294967295LL;
    return out;
}

const QRegularExpression &form()
{
    static const QRegularExpression rx(QStringLiteral("^([-+]?\\d+)(?:\\.(\\d+))?(?:( ?)(\\D.*))?$"));
    return rx;
}

// what the value should look like on the screen: the number with the format's decimal mark, the unit the
// language's ("%1 MiB" of the catalog, or the units of kit/format.cpp)
QString expectedNumber(const QString &v)
{
    const QRegularExpressionMatch m = form().match(v);
    if (!m.hasMatch())
        return QString();
    QString n = m.captured(1);
    if (m.capturedLength(2))
        n += fmt::decimalPoint() + m.captured(2);
    return n;
}

QString expectedUnitTemplate(const QString &v)
{
    const QRegularExpressionMatch m = form().match(v);
    if (!m.hasMatch() || !m.capturedLength(4))
        return QString();
    const QString t = QStringLiteral("%1") + m.captured(3) + m.captured(4);
    if (!coretext::templates().contains(t))
        return QString();
    return QCoreApplication::translate("CoreText", t.toUtf8().constData());
}

} // namespace

class TstLangValues : public QObject {
    Q_OBJECT
    QStringList m_nTemplates;
    QHash<QString, QString> m_kinds;

private slots:
    void initTestCase()
    {
        for (const QString &t : coretext::templates()) {
            const QString k = coretext::placeKinds(t);
            if (k.contains(QLatin1Char('n'))) {
                m_nTemplates << t;
                m_kinds.insert(t, k);
            }
        }
        QVERIFY2(m_nTemplates.size() > 50, qPrintable(QString::number(m_nTemplates.size())));
        qInfo("%d templates with an n place, %d formatters, %d values each", int(m_nTemplates.size()), int(formatters().size()), int(values().size()));
    }

    // every formatter writes the form the n places take (src/ui/kit/core_text.cpp valueForm), over its range
    void everyFormatterWritesAValueForm()
    {
        for (const Formatter &f : formatters())
            for (qint64 v : values()) {
                const QString s = f.format(v);
                if (s.isEmpty())   // slsk speedText(0): no speed known, nothing shown
                    continue;
                const QString marked = coretext::keptMarked(MX_TT("%1").num(s));
                QVERIFY2(!marked.contains(QChar(1)), qPrintable(QStringLiteral("%1(%2) = \"%3\" is not taken as a number").arg(QLatin1String(f.name)).arg(v).arg(s)));
            }
    }

    void everyFormatterThroughEveryNPlace_data()
    {
        QTest::addColumn<QString>("lang");
        QTest::addColumn<QString>("grouping");
        for (const translation::Language &l : translation::shippedLanguages())
            for (const char *g : {"", "dot", "comma"})
                QTest::newRow(qPrintable(l.code + QLatin1Char('/') + QLatin1String(*g ? g : "system"))) << l.code << QString::fromLatin1(g);
    }

    void everyFormatterThroughEveryNPlace()
    {
        QFETCH(QString, lang);
        QFETCH(QString, grouping);
        if (grouping.isEmpty())
            qunsetenv("MX_DIGIT_GROUPING");
        else
            qputenv("MX_DIGIT_GROUPING", grouping.toLatin1());
        translation::setLanguage(lang);
        coretext::clearCache();
        QList<QPair<QString, QString>> samples;   // formatter name, its output
        for (const Formatter &f : formatters())
            for (qint64 v : values()) {
                const QString s = f.format(v);
                if (!s.isEmpty())
                    samples << qMakePair(QString::fromLatin1(f.name), s);
            }
        int checked = 0;
        int i = 0;
        for (const QString &tmpl : std::as_const(m_nTemplates)) {
            const QString kinds = m_kinds.value(tmpl);
            // every value through this template's n places: all of them for the first n place, in turn
            for (int round = 0; round < samples.size(); round += 7) {
                const QPair<QString, QString> &s = samples.at((round + i) % samples.size());
                TypedText t{tmpl};
                QString plain = tmpl;
                for (int p = 0; p < kinds.size(); ++p) {
                    if (kinds.at(p) == QLatin1Char('n')) {
                        t = t.num(s.second);
                        plain = plain.arg(s.second);
                    } else {
                        t = t.user(QStringLiteral("Big Buck Bunny"));
                        plain = plain.arg(QStringLiteral("Big Buck Bunny"));
                    }
                }
                const QString shown = coreText(t);
                const QString marked = coretext::keptMarked(t);
                const QString why = QStringLiteral("%1 \"%2\" in \"%3\" [%4 %5]: %6").arg(s.first, s.second, tmpl, lang, grouping, shown);
                // taken: no kept span holds the value
                static const QRegularExpression keptSpan(QStringLiteral("\\x01([^\\x02]*)\\x02"));
                for (auto it = keptSpan.globalMatch(marked); it.hasNext();) {
                    const QString k = it.next().captured(1);
                    QVERIFY2(k == QLatin1String("Big Buck Bunny"), qPrintable(QStringLiteral("kept: \"%1\": ").arg(k) + why));
                }
                // the decimal mark of the format, the unit of the language; English shows the texts of the lower
                // layers as they were written (a point, the English unit)
                const QString num = lang == QLatin1String("en") ? form().match(s.second).captured(1) + (form().match(s.second).capturedLength(2) ? QLatin1Char('.') + form().match(s.second).captured(2) : QString())
                                                                : expectedNumber(s.second);
                if (!num.isEmpty())
                    QVERIFY2(shown.contains(num), qPrintable(QStringLiteral("no \"%1\": ").arg(num) + why));
                const QString unit = lang == QLatin1String("en") ? QString() : expectedUnitTemplate(s.second);
                if (!unit.isEmpty())
                    QVERIFY2(shown.contains(QString(unit).replace(QLatin1String("%1"), num)), qPrintable(QStringLiteral("no \"%1\": ").arg(unit) + why));
                // the same through the reading rule (a text that is still a plain string; a template only made typed
                // never reaches it as one)
                const QString read = coreText(plain);
                if (!num.isEmpty() && read != plain && !coretext::typedOnly(tmpl))
                    QVERIFY2(read.contains(num), qPrintable(QStringLiteral("read: no \"%1\": %2 / ").arg(num, read) + why));
                ++checked;
            }
            ++i;
        }
        qInfo("%s %s: %d fillings", qPrintable(lang), qPrintable(grouping.isEmpty() ? QStringLiteral("system") : grouping), checked);
        qunsetenv("MX_DIGIT_GROUPING");
        translation::setLanguage(QStringLiteral("en"));
    }

    // [lang-1] review 3 (1b): a typed text is translated whole whatever its values hold. Every template of the
    // catalog, its o and e places filled with hostile values (a connection "T3 or Higher", "ubuntu (1).iso",
    // "Big Buck Bunny (2008) 1080p.mkv", "Tom: admin", texts of ours, "%1"), shows exactly its translation with
    // each value as it is: the lines the brief names (chat join / leave, the Transfers status and source lines,
    // the network status lines, the server list reasons, the Connection Test items, the search suspect reasons)
    // are built this way from the source to the widget
    void typedTemplatesWithHostileValues()
    {
        translation::setLanguage(QStringLiteral("it"));
        coretext::clearCache();
        const QStringList hostile = {QStringLiteral("T3 or Higher"), QStringLiteral("ubuntu (1).iso"), QStringLiteral("Big Buck Bunny (2008) 1080p.mkv"),
                                     QStringLiteral("Tom: admin"), QStringLiteral("Connected"), QStringLiteral("Remote busy"), QStringLiteral("%1"),
                                     QStringLiteral("3 files"), QStringLiteral("a; b, c"), QStringLiteral("12.3 MiB"), QStringLiteral("Timed Out (Waiting for Network Reply)")};
        const TypedText ours = MX_TT("Connected");
        const QString oursShown = coreText(ours);
        int checked = 0;
        for (const QString &tmpl : coretext::templates()) {
            const QString kinds = coretext::placeKinds(tmpl);
            if (kinds.isEmpty() || tmpl.contains(QLatin1String("%n")))
                continue;
            const QString tr = QCoreApplication::translate("CoreText", tmpl.toUtf8().constData());
            for (const QString &h : hostile) {
                TypedText t{tmpl};
                QStringList want;
                for (int p = 0; p < kinds.size(); ++p) {
                    switch (kinds.at(p).unicode()) {
                    case 'n': t = t.num(QStringLiteral("12")); want << QStringLiteral("12"); break;
                    case 't': t = t.arg(ours); want << oursShown; break;
                    default: t = t.user(h); want << h; break;   // o and e: a value of someone else
                    }
                }
                // the translation with each place replaced once (a value "%1" stays "%1"); the values go in the
                // order of the place numbers
                QList<int> numbers;
                static const QRegularExpression placeRx(QStringLiteral("%(\\d)"));
                for (auto it = placeRx.globalMatch(tmpl); it.hasNext();) {
                    const int n = it.next().captured(1).toInt();
                    if (!numbers.contains(n))
                        numbers << n;
                }
                std::sort(numbers.begin(), numbers.end());
                QString expected;
                for (int i = 0; i < tr.size(); ++i) {
                    if (tr.at(i) == QLatin1Char('%') && i + 1 < tr.size() && tr.at(i + 1).isDigit()) {
                        const int at = numbers.indexOf(tr.at(i + 1).digitValue());
                        if (at >= 0 && at < want.size()) {
                            expected += want.at(at);
                            ++i;
                            continue;
                        }
                    }
                    expected += tr.at(i);
                }
                const QString got = coreText(t);
                QVERIFY2(got == expected, qPrintable(QStringLiteral("\"%1\" with \"%2\":\n   got  %3\n   want %4").arg(tmpl, h, got, expected)));
                ++checked;
            }
        }
        qInfo("%d typed fillings, every one translated whole with its values as they are", checked);
        translation::setLanguage(QStringLiteral("en"));
    }

    // the search suspect reasons through the real code (search_hygiene.cpp) with names that look like ours
    void suspectReasonsWithHostileNames()
    {
        translation::setLanguage(QStringLiteral("it"));
        coretext::clearCache();
        struct Case { const char *name; qint64 size; MediaType type; const char *gone; const char *kept; };
        const Case cases[] = {
            {"Big Buck Bunny (2008) 1080p.mkv", 12900000, MediaType::Any, "too small", "1080p"},
            {"Big Buck Bunny (2008) 1080p.mkv.zip", 5000000, MediaType::Any, "archive", ".mkv.zip"},
            {"Big Buck Bunny (2008) 1080p.mkv.exe", 5000000, MediaType::Any, "executable", ""},
            {"Big Buck Bunny (2008) 1080p.mkv", 512, MediaType::Any, "too small for a video", "512"},
            {"debian-12.iso", 700LL << 20, MediaType::Video, "listed as", ""},
        };
        for (const Case &c : cases) {
            SearchHit h;
            h.fileName = QString::fromUtf8(c.name);
            h.size = c.size;
            const ShownText why = hygiene::suspectReason(h, c.type);
            QVERIFY2(!why.isEmpty(), c.name);
            QVERIFY2(!why.typed().isNull(), c.name);   // typed from the source
            const QString got = coreText(why);
            QVERIFY2(!got.contains(QLatin1String(c.gone)), qPrintable(why + QStringLiteral(" -> ") + got));
            if (*c.kept)
                QVERIFY2(got.contains(QLatin1String(c.kept)), qPrintable(why + QStringLiteral(" -> ") + got));
        }
        translation::setLanguage(QStringLiteral("en"));
    }

    // [lang-1] round 5 review (build/review/probe3/typed2.cpp): the Transfers status wrapped by download.cpp
    // (Download::info: "%1 (verified: %2)", "%1 (OctoMX was not closed properly)", the streaming note "%1 (%2)")
    // keeps the pieces of the status inside it: an index name of the user's that reads like our words ("Seeding,
    // Queued") stays as it is, and the whole is shown in Italian. A ShownText cannot be put in with ours() any more
    // (mx/typed_text.h: deleted), so these are built with arg() as download.cpp builds them
    void wrappedStatusKeepsItsPieces()
    {
        translation::setLanguage(QStringLiteral("it"));
        coretext::clearCache();
        QStringList names;
        for (const QString &t : coretext::templates())
            if (!t.contains(QLatin1Char('%')) && t.size() <= 30)
                names << t;
        names << QStringLiteral("Seeding, Queued") << QStringLiteral("Idle, Queued") << QStringLiteral("My Index (Paused)")
              << QStringLiteral("Seeding: Queued") << QStringLiteral("BitSearch") << QStringLiteral("Big Buck Bunny (2008) 1080p.mkv")
              << QStringLiteral("ubuntu (1).iso") << QStringLiteral("%1");
        const QString finding = coreText(MX_TT("Finding sources..."));
        int checked = 0;
        for (const QString &name : std::as_const(names)) {
            const TypedText inner = MX_TT("%1 (%2 reported %3, %4)")
                                        .arg(MX_TT("Finding sources... %1").arg(MX_TT("looking for peers (DHT, trackers)")))
                                        .arg(TypedText::outside(name))
                                        .arg(typedNoun(3, QStringLiteral("seed")))
                                        .arg(typedNoun(5, QStringLiteral("peer")));
            ShownText st;
            st = inner;
            const QString innerShown = coreText(st);
            QVERIFY2(innerShown.contains(name), qPrintable(name + QStringLiteral(" -> ") + innerShown));
            const TypedText note = MX_TT("Streaming: %1, %2 buffered ahead").arg(typedNoun(1, QStringLiteral("player"))).num(QStringLiteral("2.5 MB"));
            const QList<TypedText> wrapped = {
                MX_TT("%1 (%2)").arg(note).arg(st),
                MX_TT("%1 (verified: %2)").arg(st).arg(MX_TT("Remotely Queued")),
                MX_TT("%1 (OctoMX was not closed properly)").arg(st),
            };
            for (const TypedText &w : wrapped) {
                const QString got = coreText(w);
                // the status inside is shown exactly as it is shown alone: its name kept, its words in Italian
                QVERIFY2(got.contains(innerShown), qPrintable(QStringLiteral("[%1]\n   en: %2\n   it: %3").arg(name, w.english(), got)));
                // our words around it in Italian (the name itself may be one of our texts, "Finding sources...")
                const QString around = QString(got).remove(name);
                QVERIFY2(!around.contains(QLatin1String("Finding sources")) && around.contains(finding.left(8)), qPrintable(got));
                QVERIFY2(got != w.english(), qPrintable(got));
                ++checked;
            }
        }
        qInfo("%d wrapped statuses of %d names: 0 altered, each shown in Italian", checked, int(names.size()));
        translation::setLanguage(QStringLiteral("en"));
    }
};

QTEST_MAIN(TstLangValues)
#include "tst_lang_values.moc"

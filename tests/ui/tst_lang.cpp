// SPDX-License-Identifier: GPL-3.0-or-later
// [lang-1] OctoMX in several languages: the shipped languages and Qt's own translations are embedded, the
// language list of Settings > Appearance stores the choice and offers the restart, the language is chosen
// at start (setting, --language / MX_LANGUAGE, a script's first line), English plurals read right without
// any setup, the core's English texts and the units are shown translated, and the fitter makes room for a
// longer translation while it never touches English.
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <algorithm>
#include <random>
#include <QtCore/QSet>
#include <QtCore/QRegularExpression>
#include <QtCore/QTranslator>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtGui/QGlyphRun>
#include <QtGui/QRawFont>
#include <QtGui/QTextLayout>
#include <QtWidgets/QApplication>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPushButton>

#include "mock/mock_core.h"
#include "mx/log_text.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/dialogs/settings_pages.h"
#include "ui/dialogs/setup_wizard.h"
#include "ui/kit/theme.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/kit/fit_check.h"
#include "ui/kit/fit_layout.h"
#include "ui/kit/format.h"
#include "ui/kit/translation.h"
#include "ui/kit/widgets.h"
#include "ui/models/server_model.h"
#include "ui/restart.h"
#include "ui/script_driver.h"
#include "ui/update_ui.h"

using namespace mx;
using namespace mx::ui;

namespace {
// the place numbers of a template, %1 first (a typed text takes its values in this order)
QList<int> placesOfText(const QString &t)
{
    QList<int> out;
    static const QRegularExpression rx(QStringLiteral("%(\\d)"));
    for (auto it = rx.globalMatch(t); it.hasNext();) {
        const int n = it.next().captured(1).toInt();
        if (!out.contains(n))
            out << n;
    }
    std::sort(out.begin(), out.end());
    return out;
}
} // namespace

class TstLang : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    Core *m_core = nullptr;
    QStringList m_asked;
    bool m_answer = false;
    int m_quits = 0;

private slots:
    void initTestCase()
    {
        // [lang-2b] these checks expect an English system (the "System language" entry, English after a reset,
        // "2.00 KB"): say so instead of assuming it, so the test passes on a Russian or Italian machine too
        translation::setSystemLanguagesForTests({QStringLiteral("en-US")});
        qputenv("MX_DIGIT_GROUPING", "comma");
        QVERIFY(m_dir.isValid());
        MockOptions o;
        o.frozen = true;
        m_core = createMockCoreWithOptions(m_dir.filePath(QStringLiteral("profile")), o);
        Colors::instance()->attach(m_core->settings());
        m_core->start();
        g_askRestartHook = [this](const QString &t) {
            m_asked << t;
            return m_answer;
        };
        g_restartQuitHook = [this] { ++m_quits; };
    }

    void cleanupTestCase()
    {
        translation::setForcedLanguage(QString());
        translation::setLanguage(QStringLiteral("en"));
        g_askRestartHook = {};
        g_restartQuitHook = {};
        delete m_core;
        Colors::instance()->attach(nullptr);
    }

    // before anything chose a language (the tests, the first moment of the program): "1 file", not "1 file(s)"
    void englishPluralsWithoutSetup()
    {
        QCOMPARE(translation::currentLanguage(), QStringLiteral("en"));
        QCOMPARE(QCoreApplication::translate("mx::ui::SearchTab", "%n result(s)", nullptr, 1), QStringLiteral("1 result"));
        QCOMPARE(QCoreApplication::translate("mx::ui::SearchTab", "%n result(s)", nullptr, 3), QStringLiteral("3 results"));
        // a sentence "(s)" cannot say (tools/lang/en_plurals.txt)
        QCOMPARE(QCoreApplication::translate("mx::ui::TrayController", "There are %n active downloads.", nullptr, 1),
                 QStringLiteral("There is 1 active download."));
    }

    void shippedLanguagesAreEmbedded()
    {
        const QList<translation::Language> langs = translation::shippedLanguages();
        QVERIFY(langs.size() >= 2);
        QCOMPARE(langs.first().code, QStringLiteral("en"));
        bool italian = false;
        for (const translation::Language &l : langs) {
            if (l.code == QLatin1String("en"))
                continue;
            italian = italian || (l.code == QLatin1String("it") && l.name == QLatin1String("Italiano"));
            QVERIFY2(QFile::exists(QStringLiteral(":/i18n/octomx_%1.qm").arg(l.code)), qPrintable(l.code));
            // Qt's own texts (the buttons of message boxes, the file dialog) in the same language
            QVERIFY2(QFile::exists(QStringLiteral(":/i18n/qtbase_%1.qm").arg(l.code)), qPrintable(l.code));
        }
        QVERIFY(italian);
        QVERIFY(!translation::isShipped(QStringLiteral("pseudo")));
        QVERIFY(QFile::exists(QStringLiteral(":/i18n/catalog.qm")));
    }

    void settingResolves()
    {
        QCOMPARE(translation::resolve(QStringLiteral("en")), QStringLiteral("en"));
        QCOMPARE(translation::resolve(QStringLiteral("it")), QStringLiteral("it"));
        QCOMPARE(translation::resolve(QStringLiteral("pseudo")), QStringLiteral("pseudo"));
        QCOMPARE(translation::resolve(QStringLiteral("xx")), QStringLiteral("en"));   // not shipped
        const QString sys = translation::resolve(QStringLiteral("system"));
        QVERIFY(sys == QLatin1String("en") || translation::isShipped(sys));
        QCOMPARE(translation::resolve(QString()), sys);
        // new and existing profiles: the system's language
        QCOMPARE(m_core->settings()->s(keys::misc::Language), QStringLiteral("system"));
    }

    void languageChoiceTakesEffectAtTheNextStart()
    {
        Settings *s = m_core->settings();
        translation::follow(s);
        const QString before = translation::currentLanguage();
        SettingsDialog d(m_core, nullptr);
        QVERIFY(d.showPage(QStringLiteral("appearance")));
        auto *list = d.findChild<QComboBox *>(QStringLiteral("set_misc_language"));
        QVERIFY(list);
        QVERIFY(!list->toolTip().isEmpty());
        QCOMPARE(list->itemData(0).toString(), QStringLiteral("system"));
        QVERIFY(list->itemText(0).startsWith(QStringLiteral("System language (")));
        QCOMPARE(list->itemText(list->findData(QStringLiteral("en"))), QStringLiteral("English"));
        const int it = list->findData(QStringLiteral("it"));
        QVERIFY(it > 0);
        QCOMPARE(list->itemText(it), QStringLiteral("Italiano"));
        // Later: stored, nothing restarts, the running program keeps its language
        m_answer = false;
        m_asked.clear();
        list->setCurrentIndex(it);
        emit list->activated(it);
        QCOMPARE(s->s(keys::misc::Language), QStringLiteral("it"));
        QCOMPARE(translation::wantedLanguage(s), QStringLiteral("it"));
        QCOMPARE(m_asked.size(), 1);
        QVERIFY(m_asked.first().contains(QStringLiteral("Italiano")));
        QVERIFY(!restartRequested());
        QCOMPARE(translation::currentLanguage(), before);
        // the same choice again changes nothing: no question
        emit list->activated(it);
        QCOMPARE(m_asked.size(), 1);
        // Restart Now: the safe exit starts and the program is marked to start again
        m_answer = true;
        const int en = list->findData(QStringLiteral("en"));
        list->setCurrentIndex(en);
        emit list->activated(en);
        QCOMPARE(s->s(keys::misc::Language), QStringLiteral("en"));
        QCOMPARE(m_asked.size(), 2);
        QCOMPARE(m_quits, 1);
        QVERIFY(restartRequested());
        // what the next start does (app/main.cpp): follow() before any window
        s->setValue(keys::misc::Language, QStringLiteral("it"));
        translation::follow(s);
        QCOMPARE(translation::currentLanguage(), QStringLiteral("it"));
        s->setValue(keys::misc::Language, QStringLiteral("system"));
        translation::setLanguage(QStringLiteral("en"));
    }

    void forcedLanguageWins()
    {
        Settings *s = m_core->settings();
        s->setValue(keys::misc::Language, QStringLiteral("it"));
        translation::setForcedLanguage(QStringLiteral("en"));
        translation::follow(s);
        QCOMPARE(translation::currentLanguage(), QStringLiteral("en"));
        translation::setForcedLanguage(QStringLiteral("pseudo"));
        translation::follow(s);
        QCOMPARE(translation::currentLanguage(), QStringLiteral("pseudo"));
        // [lang-1] a restart drops the forced language: the settings' language is what it shows, and what
        // the restart question of Settings and the wizard compares (a choice under --language asks too)
        QCOMPARE(translation::wantedLanguage(s), QStringLiteral("pseudo"));
        QCOMPARE(translation::nextStartLanguage(s), QStringLiteral("it"));
        translation::setForcedLanguage(QString());
        s->setValue(keys::misc::Language, QStringLiteral("system"));
        translation::setLanguage(QStringLiteral("en"));
    }

    void scriptChoosesTheLanguage()
    {
        const QString path = m_dir.filePath(QStringLiteral("lang.mxs"));
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("# a comment\n\nlanguage it\nshot x.png\n");
        f.close();
        QCOMPARE(ScriptDriver::languageOf(path), QStringLiteral("it"));
        QFile g(path);
        QVERIFY(g.open(QIODevice::WriteOnly));
        g.write("shot x.png\nlanguage it\n");   // only as the first command
        g.close();
        QVERIFY(ScriptDriver::languageOf(path).isEmpty());
    }

    // the core's English texts (MX_TR) and the units in the language shown; English untouched
    void coreTextsAndUnitsFollowTheLanguage()
    {
        translation::setLanguage(QStringLiteral("en"));
        QCOMPARE(coreText(QStringLiteral("Remotely Queued")), QStringLiteral("Remotely Queued"));
        QCOMPARE(fmt::size(2048), QStringLiteral("2.00 KB"));
        translation::setLanguage(QStringLiteral("pseudo"));
        const QString q = coreText(QStringLiteral("Remotely Queued"));
        QVERIFY2(q.startsWith(QLatin1Char('[')) && q != QLatin1String("Remotely Queued"), qPrintable(q));
        QVERIFY2(fmt::size(2048) != QLatin1String("2.00 KB"), qPrintable(fmt::size(2048)));
        QVERIFY(fmt::size(2048).startsWith(QStringLiteral("2.00 ")));
        // a template: the number stays, the noun gets its plural form
        const QString sharing = coreText(MX_TR("Sharing %1 (%2)").arg(countNoun(3, MX_TR("file"))).arg(QStringLiteral("12.5 MB")));
        QVERIFY2(sharing.contains(QLatin1Char('3')) && !sharing.contains(QLatin1String("Sharing")), qPrintable(sharing));
        // a text the catalog does not know stays as it is (a server's message)
        QCOMPARE(coreText(QStringLiteral("zz unknown zz")), QStringLiteral("zz unknown zz"));
        translation::setLanguage(QStringLiteral("en"));
        QCOMPARE(fmt::size(2048), QStringLiteral("2.00 KB"));
    }

    // [lang-1] every text the lower layers make (MX_TR, collected into core_texts_gen.h) comes back translated
    // from coreText() in every shipped language: each text and noun is in the language's file, a translation
    // equal to the English only when translations/same_<lang>.txt lists it, and a template filled with values
    // of each kind of place comes back whole (its own words translated, the values where the template has them)
    // [lang-4] every hand-written tool tip of a setting is found translated in every shipped language. The seven ed3k
    // tips of 6.02 were marked QT_TR_NOOP in a table that is read with QObject::tr(): lupdate filed them under the
    // context "mx::ui", the translators translated them there, and no language ever showed them
    void everySettingTipTranslatesInEveryLanguage()
    {
        const QStringList keys = settingTipKeys();
        QVERIFY(keys.size() > 100);
        translation::setLanguage(QStringLiteral("en"));
        QHash<QString, QString> english;
        for (const QString &k : keys)
            english.insert(k, settingTip(k));
        QStringList bad;
        for (const translation::Language &l : translation::shippedLanguages()) {
            if (l.code == QLatin1String("en"))
                continue;
            QVERIFY(translation::setLanguage(l.code));
            for (const QString &k : keys)   // the default and the restart note after the text are translated anyway
                if (settingTip(k).startsWith(english.value(k).left(30)))
                    bad << QStringLiteral("%1 %2: \"%3\"").arg(l.code, k, english.value(k).left(70));
        }
        translation::setLanguage(QStringLiteral("en"));
        QVERIFY2(bad.isEmpty(), qPrintable(QString::number(bad.size()) + QStringLiteral(" tips shown in English:\n") + bad.join(QLatin1Char('\n'))));
    }

    // [lang-4] the ed3k texts the demo core never shows, through the code that shows them: the Networks row
    // (ServerModel), the plugin's status, Connection Test rows and source states (coreText of its typed texts)
    void ed3kRowsAndStatesAreTranslated()
    {
        NetworkStatus st;
        st.net = Net::Ed3k;
        st.state = ConnState::Connected;
        st.statusText = MX_TT("Connected (%1, %2)").arg(typedNoun(14, MX_TR("node"))).arg(typedNoun(1, MX_TR("index node")));
        const QList<TypedText> texts = {
            MX_TT("Looking for nodes..."),                                               // the Networks row
            MX_TT("in touch with the ed3k network"),                                     // Connection Test
            MX_TT("ed3k is a preview: a later draft may need a newer OctoMX."),
            MX_TT("draft %1, wire version %2").user(QStringLiteral("00")).num(1),
            MX_TT("Waiting: another download asks this user first"),                     // Transfers sources
            MX_TT("Different size: this download is %1 bytes, this user has %2 bytes").num(Q_INT64_C(6114656256)).num(Q_INT64_C(6114656000)),
        };
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
        const QString rowEn = ServerModel::networkRowText(st, true);
        QStringList en;
        for (const TypedText &t : texts)
            en << coreText(t);
        QCOMPARE(rowEn, QStringLiteral("[ed3k (preview)]  Connected (14 nodes, 1 index node)"));
        for (const char *c : {"it", "ru", "fr"}) {
            const QString code = QString::fromLatin1(c);
            QVERIFY(translation::setLanguage(code));
            coretext::clearCache();
            const QString row = ServerModel::networkRowText(st, true);
            qInfo().noquote() << code << "Networks row:" << row;
            QVERIFY2(row != rowEn && !row.contains(QLatin1String("preview")) && !row.contains(QLatin1String("Connected")), qPrintable(row));
            for (int i = 0; i < texts.size(); ++i) {
                const QString t = coreText(texts.at(i));
                qInfo().noquote() << code << ":" << t;
                QVERIFY2(t != en.at(i), qPrintable(t));
            }
        }
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
    }

    void everyCoreTextTranslatesInEveryLanguage()
    {
        const QStringList texts = coretext::templates();
        QVERIFY(texts.size() > 1000);
        static const QRegularExpression place(QStringLiteral("%(\\d)"));
        static const QRegularExpression word(QStringLiteral("[A-Za-z]{2,}"));
        for (const translation::Language &l : translation::shippedLanguages()) {
            if (l.code == QLatin1String("en"))
                continue;
            QSet<QString> same;
            {
                QFile f(QStringLiteral(MX_LANG_SOURCE_DIR "/translations/same_%1.txt").arg(l.code));
                if (f.open(QIODevice::ReadOnly | QIODevice::Text))
                    for (const QString &line : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n')))
                        if (!line.trimmed().isEmpty() && !line.startsWith(QLatin1Char('#')))
                            same.insert(line.trimmed());
            }
            QTranslator qm;
            QVERIFY(qm.load(QStringLiteral(":/i18n/octomx_%1.qm").arg(l.code)));
            translation::setLanguage(l.code);
            coretext::clearCache();
            QStringList bad;
            int typedOnlyChecked = 0;
            const QString known = QStringLiteral("Remotely Queued");   // a text of ours for "t" and "e" places
            const QString knownTr = QCoreApplication::translate("CoreText", "Remotely Queued");
            const QString num = QStringLiteral("2.5 MB");
            const QString numTr = QStringLiteral("2") + fmt::decimalPoint() + QStringLiteral("5 ") +
                                  QCoreApplication::translate("Format", "MB", "unit: megabytes");
            for (const QString &t : texts) {
                const QByteArray src = t.toUtf8();
                const QString tr = qm.translate("CoreText", src.constData());
                if (tr.isEmpty()) {
                    bad << QStringLiteral("missing: ") + t;
                    continue;
                }
                if (tr == t && t.contains(word) && !same.contains(t.trimmed()))
                    bad << QStringLiteral("unchanged: ") + t;
                if (!t.contains(place)) {
                    if (coreText(t) != tr)
                        bad << QStringLiteral("not found: ") + t;
                    continue;
                }
                // fill each place by its kind; plain values are made-up words no template has
                const QString kinds = coretext::placeKinds(t);
                QHash<int, QString> in, want;
                QRegularExpressionMatchIterator it = place.globalMatch(t);
                while (it.hasNext()) {
                    const int n = it.next().captured(1).toInt();
                    const QChar k = n - 1 < kinds.size() ? kinds.at(n - 1) : QLatin1Char('o');
                    if (k == QLatin1Char('t') || k == QLatin1Char('e')) {
                        in[n] = known;
                        want[n] = knownTr;
                    } else if (k == QLatin1Char('n')) {
                        in[n] = num;
                        want[n] = numTr;
                    } else {
                        in[n] = QStringLiteral("Zqx%1v").arg(n);
                        want[n] = in[n];
                    }
                }
                // two places side by side ("%1%2", notes the code appends) cannot be told apart: the value
                // goes into the last of them
                static const QRegularExpression adjacent(QStringLiteral("%(\\d)(?=%\\d)"));
                QRegularExpressionMatchIterator adj = adjacent.globalMatch(t);
                while (adj.hasNext()) {
                    const int n = adj.next().captured(1).toInt();
                    in[n].clear();
                    want[n].clear();
                }
                auto fill = [](const QString &tmpl, const QHash<int, QString> &v) {
                    QString out;
                    for (int i = 0; i < tmpl.size(); ++i) {
                        if (tmpl.at(i) == QLatin1Char('%') && i + 1 < tmpl.size() && tmpl.at(i + 1).isDigit() && v.contains(tmpl.at(i + 1).digitValue())) {
                            out += v.value(tmpl.at(i + 1).digitValue());
                            ++i;
                        } else {
                            out += tmpl.at(i);
                        }
                    }
                    return out;
                };
                const QString english = fill(t, in);
                // a template only made typed (MX_TT) is shown from its pieces, never read from a string
                QString got;
                if (coretext::typedOnly(t)) {
                    TypedText typed(t);
                    for (int n : placesOfText(t)) {
                        const QChar k = n - 1 < kinds.size() ? kinds.at(n - 1) : QLatin1Char('o');
                        if (k == QLatin1Char('t') || k == QLatin1Char('e'))
                            typed.arg(TypedText::untyped(in.value(n)));
                        else if (k == QLatin1Char('n'))
                            typed.num(in.value(n));
                        else
                            typed.user(in.value(n));
                    }
                    got = coreText(typed);
                    ++typedOnlyChecked;
                } else {
                    got = coreText(english);
                }
                const QString expected = fill(tr, want);
                if (got != expected)
                    bad << QStringLiteral("template: %1\n      gave: %2\n      want: %3").arg(english, got, expected);
            }
            for (const QString &p : coretext::nounPlurals()) {
                const QString two = QStringLiteral("2 ") + p;
                if (coreText(two) == two && !same.contains(QStringLiteral("%n ") + p))
                    bad << QStringLiteral("noun unchanged: ") + two;
            }
            qInfo("%s: %d templates read from strings, %d only typed (shown from their pieces)", qPrintable(l.code),
                  int(std::count_if(texts.cbegin(), texts.cend(), [](const QString &x) { return x.contains(QLatin1Char('%')) && !coretext::typedOnly(x); })),
                  typedOnlyChecked);
            translation::setLanguage(QStringLiteral("en"));
            coretext::clearCache();
            for (const QString &b : std::as_const(bad))   // every one (QTest cuts a long message)
                qInfo("%s: %s", qPrintable(l.code), qPrintable(b));
            QVERIFY2(bad.isEmpty(), qPrintable(l.code + QStringLiteral(": ") + QString::number(bad.size()) + QStringLiteral(" problem(s)\n  ") +
                                               bad.mid(0, 10).join(QStringLiteral("\n  "))));
        }
    }

    // [lang-1] review 2, the reviewer's probes as tests (build/review/probe): probe5 (texts shaped as the core
    // builds them, remote and system texts in their places), probe9 (an "e" place with a remote text that holds
    // ours), probe6 (texts the core used to build from pieces, now whole), probe8 (the cost of long texts)
    void reviewProbesAsTests()
    {
        translation::setLanguage(QStringLiteral("it"));
        coretext::clearCache();
        auto it = [](const char *s) { return QCoreApplication::translate("CoreText", s); };
        // probe5 and probe9: the value stays exactly as it is, the template's words are translated
        const QList<QPair<QString, QString>> kept = {
            // ("Error: %1" is an e place: an error that is exactly one of our texts, "Connection refused", is
            // translated; one that is not stays as it is)
            {MX_TR("Error: %1").arg(QStringLiteral("Connection refused by 192.0.2.7")), QStringLiteral("Connection refused by 192.0.2.7")},
            {MX_TR("Error: %1").arg(QStringLiteral("No such file or directory")), QStringLiteral("No such file or directory")},
            {MX_TR("Cannot open %1: %2").arg(QStringLiteral("/home/u/Ubuntu.torrent"), QStringLiteral("File not found")), QStringLiteral("File not found")},
            {MX_TR("Hashing %1 of %2: %3").arg(3).arg(10).arg(QStringLiteral("Complete")), QStringLiteral("Complete")},
            {MX_TR("Hashing %1 of %2: %3").arg(3).arg(10).arg(QStringLiteral("Connection timed out")), QStringLiteral("Connection timed out")},
            {MX_TR("Hashing %1 of %2: %3").arg(3).arg(10).arg(QStringLiteral("/srv/Big Buck Bunny/Queued")), QStringLiteral("/srv/Big Buck Bunny/Queued")},
            {MX_TR("No such user: %1").arg(QStringLiteral("Connected")), QStringLiteral("Connected")},
            {MX_TR("No such user: %1").arg(QStringLiteral("Connection timed out")), QStringLiteral("Connection timed out")},
            {MX_TR("\"%1\" is here already: %2").arg(QStringLiteral("Big Buck Bunny.mkv"), QStringLiteral("/home/u/Downloads/Big Buck Bunny.mkv")),
             QStringLiteral("/home/u/Downloads/Big Buck Bunny.mkv")},
            // (the reason is always one of ours, userWentOffline(): a name that reads like one stays)
            {MX_TR("%1 in a row: %2").arg(countNoun(3, MX_TR("failure")), QStringLiteral("HTTP 503: Not found")), QStringLiteral("HTTP 503: Not found")},
        };
        for (const auto &c : kept) {
            const QString got = coreText(c.first);
            QVERIFY2(got.contains(c.second) && got != c.first, qPrintable(c.first + QStringLiteral("\n    -> ") + got));
        }
        {
            const QString got = coreText(MX_TT("%1 is flooding the room and has been muted.").user(QStringLiteral("Connected")));
            QVERIFY2(got.startsWith(QLatin1String("Connected ")) && !got.contains(QLatin1String("flooding")), qPrintable(got));
        }
        {
            const QString got = coreText(MX_TT("%1 is offline (%2).").user(QStringLiteral("Peer said: Connection timed out")).arg(MX_TT("connection lost")));
            QVERIFY2(got.contains(QLatin1String("Peer said: Connection timed out")) && !got.contains(QLatin1String("is offline")), qPrintable(got));
        }
        // made only typed now (overlay_chat.cpp, the sources, the proxy): the other side's text stays
        for (const auto &c : QList<QPair<TypedText, QString>>{
                 {MX_TT("%1 has left the room (%2)").user(QStringLiteral("Timed out")).arg(MX_TT("timed out")), QStringLiteral("Timed out")},
                 {MX_TT("%1, retry in %2 s").maybe(QStringLiteral("Peer said: Connection timed out")).num(5), QStringLiteral("Peer said: Connection timed out")},
                 {MX_TT("connect failed: %1").maybe(QStringLiteral("proxy: Connection refused")), QStringLiteral("proxy: Connection refused")}}) {
            const QString got = coreText(c.first);
            QVERIFY2(got.contains(c.second) && got != c.first.english(), qPrintable(got));
        }
        // "Refused: %1" is made only typed now (slsk_source.cpp): the other side's word stays, ours is translated
        for (const char *w : {"Queued", "Banned", "Cancelled"}) {
            const QString got = coreText(MX_TT("Refused: %1").user(QString::fromLatin1(w)));
            QVERIFY2(got.contains(QLatin1String(w)) && !got.contains(QLatin1String("Refused")), qPrintable(got));
        }
        // the cells that used to be split, typed now with the classic wording: a tracker's message, another
        // router's name (review 3)
        const QList<QPair<TypedText, QString>> keptTyped = {
            {MX_TT("%1, scrape %2, %3").user(QStringLiteral("Torrent not registered, Unavailable, Timed out")).arg(typedNoun(3, MX_TR("seed")))
                 .arg(typedNoun(2, MX_TR("peer"))),
             QStringLiteral("Torrent not registered, Unavailable, Timed out")},
            {MX_TT("Mapped by %1 on %2").user(QStringLiteral("UPnP")).user(QStringLiteral("FRITZ!Box, Connected")), QStringLiteral("FRITZ!Box, Connected")},
        };
        for (const auto &c : keptTyped) {
            const QString got = coreText(c.first);
            QVERIFY2(got.contains(c.second) && got != c.first.english(), qPrintable(c.first.english() + QStringLiteral("\n    -> ") + got));
        }
        // probe6: the texts the core used to build from pieces are whole texts now and translate completely
        const QString verified = MX_TR("%1 (verified: %2)").arg(programText(MX_TR("Transferring")),
                                                                programText(MX_TR("block hashes arrived: only the damaged parts are downloaded again")));
        const QList<QPair<QString, QString>> whole = {
            {verified, it("%1 (verified: %2)").arg(it("Transferring"), it("block hashes arrived: only the damaged parts are downloaded again"))},
            {MX_TR("Verifying %1%... (%2)").arg(42).arg(countNoun(3, MX_TR("part"))),   // [plural-1] the count is a counted text now
             it("Verifying %1%... (%2)").arg(42).arg(coreText(countNoun(3, MX_TR("part"))))},
            {MX_TR("%1 (OctoMX was not closed properly)").arg(programText(MX_TR("Verifying %1%...").arg(42))),
             it("%1 (OctoMX was not closed properly)").arg(it("Verifying %1%...").arg(42))},
            {MX_TR("%1, not listening").arg(programText(MX_TR("DHT: %1, %2").arg(countNoun(312, MX_TR("node")), countNoun(2, MX_TR("torrent"))))),
             it("%1, not listening").arg(it("DHT: %1, %2").arg(coreText(countNoun(312, MX_TR("node"))), coreText(countNoun(2, MX_TR("torrent")))))},
            {MX_TR("%1, %2 via trackers").arg(programText(MX_TR("%1 connected").arg(countNoun(12, MX_TR("peer")))), countNoun(3, MX_TR("peer"))),
             it("%1, %2 via trackers").arg(it("%1 connected").arg(coreText(countNoun(12, MX_TR("peer")))), coreText(countNoun(3, MX_TR("peer"))))},
            {MX_TR("none (searched once), %1 with this name but another size").arg(3),
             it("none (searched once), %1 with this name but another size").arg(3)},
            {MX_TR("Finding sources... - %1").arg(programText(MX_TR("%1 known (%2), Auto Find Sources off").arg(3).arg(QStringLiteral("BT 2, eD2k 1")))),
             it("Finding sources... - %1").arg(it("%1 known (%2), Auto Find Sources off").arg(3).arg(QStringLiteral("BT 2, eD2k 1")))},
        };
        // (the outer template of each, in order: one made only typed in the program never reaches the reading as a
        // string, its typed form is checked by everyCoreTextTranslatesInEveryLanguage and tst_lang_values)
        const QStringList outer = {QStringLiteral("%1 (verified: %2)"), QStringLiteral("Verifying %1%... (%2)"),
                                   QStringLiteral("%1 (OctoMX was not closed properly)"), QStringLiteral("%1, not listening"),
                                   QStringLiteral("%1, %2 via trackers"), QStringLiteral("none (searched once), %1 with this name but another size"),
                                   QStringLiteral("Finding sources... - %1")};
        QCOMPARE(outer.size(), whole.size());
        int asStrings = 0;
        for (int i = 0; i < whole.size(); ++i) {
            if (coretext::typedOnly(outer.at(i)))
                continue;
            QCOMPARE(coreText(whole.at(i).first), whole.at(i).second);
            ++asStrings;
        }
        qInfo("probe6 whole texts read as strings: %d of %d (the others are made only typed)", asStrings, int(whole.size()));
        // a stream note with the row's state: the frame with the most of the text translated wins
        // (typed, as the program makes it: transfer_model / stream_service)
        const TypedText row = MX_TT("%1 (%2)").arg(MX_TT("Streaming: idle, no player (the cache goes in %1)").arg(MX_TT("%1 min").num(5))).arg(MX_TT("Transferring"));
        QVERIFY2(!coreText(row).contains(QStringLiteral("idle, no player")) && !coreText(row).contains(QStringLiteral("Transferring")), qPrintable(coreText(row)));
        // probe8: long or nested texts stay cheap
        const QStringList longOnes = {
            QStringLiteral("Connected: ").repeated(12) + QStringLiteral("Idle"),
            QStringLiteral("Idle, ").repeated(40) + QStringLiteral("Idle"),
            QStringLiteral("Failed: Idle (unverified), but Queued; ").repeated(10),
            QStringLiteral("x: ").repeated(200) + QStringLiteral("Connection timed out"),
            QStringLiteral("Hashing 3 of 10: ") + QString(3000, QLatin1Char('a')),
            QStringLiteral("%1 (%2) ").repeated(50),
        };
        for (const QString &c : longOnes) {
            coretext::clearCache();
            QElapsedTimer t;
            t.start();
            coreText(c);
            QVERIFY2(t.elapsed() < 1000, qPrintable(QStringLiteral("%1 ms for %2").arg(t.elapsed()).arg(c.left(60))));
        }
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
    }

    // [lang-1] review 3: one text costs at most about 20 ms whatever its length and content (a work budget, after
    // which the text is shown as it is), and the cache holds at most 16 MiB (the reviewer's probes,
    // build/review/probe3/cost.cpp and scale3.cpp). The limit here is 150 ms per text: a loaded test machine.
    void costIsBounded()
    {
        translation::setLanguage(QStringLiteral("it"));
        QList<QPair<QString, QString>> cases;
        std::mt19937 rng(5);
        const QStringList words = coretext::templates();
        const QStringList seps = {QStringLiteral(", "), QStringLiteral("; "), QStringLiteral(": "), QStringLiteral(" ("), QStringLiteral(") "),
                                  QStringLiteral(" of "), QStringLiteral(" to "), QStringLiteral(" ")};
        for (int len : {1500, 3000, 4000, 8000, 16000, 50000}) {
            QString s;
            while (s.size() < len)
                s += words.at(int(rng() % words.size())) + seps.at(int(rng() % seps.size()));
            s.truncate(len);
            cases << qMakePair(QStringLiteral("our words and separators, %1 characters").arg(len), QStringLiteral("%1, retry in %2 s").arg(s).arg(30));
        }
        const QString big(100000, QLatin1Char('a'));
        QString bigWords;
        while (bigWords.size() < 100000)
            bigWords += QStringLiteral("Big Buck Bunny (2008): of, to; at ");
        cases << qMakePair(QStringLiteral("100k name"), QStringLiteral("Cannot open %1: Permission denied").arg(big))
              << qMakePair(QStringLiteral("100k words"), QStringLiteral("Cannot open ") + bigWords + QStringLiteral(": Permission denied"))
              << qMakePair(QStringLiteral("100k chat join"), bigWords + QStringLiteral(" (DSL 3 files) has entered"));
        QString nest = QStringLiteral("Remotely Queued");
        for (int i = 0; i < 40; ++i)
            nest = QStringLiteral("%1 (confirmed)").arg(nest);
        cases << qMakePair(QStringLiteral("40 x (confirmed)"), nest);
        QString nest3 = QStringLiteral("Remotely Queued");
        for (int i = 0; i < 12; ++i)
            nest3 = QStringLiteral("%1, %2").arg(nest3, nest3).left(200000);
        cases << qMakePair(QStringLiteral("12 x doubled"), nest3);
        double worst = 0;
        for (const auto &c : std::as_const(cases)) {
            QString out;
            double ms = 0;
            for (int turn = 0; turn < 3; ++turn) {   // the best of three: a busy machine can take the processor away once
                coretext::clearCache();
                QElapsedTimer t;
                t.start();
                out = coreText(c.second);
                const double now = double(t.nsecsElapsed()) / 1e6;
                ms = turn == 0 ? now : qMin(ms, now);
                if (ms < 40) break;
            }
            worst = qMax(worst, ms);
            qInfo("%-45s %8.1f ms%s", qPrintable(c.first), ms, coretext::lastTextOverBudget() ? "  (budget spent: shown as it is)" : "");
            // about 20 ms of CPU (the budget); wall time on a loaded test machine gets a margin
            QVERIFY2(ms < 80, qPrintable(QStringLiteral("%1: %2 ms").arg(c.first).arg(ms)));
            QVERIFY(out.size() >= c.second.size() / 2);
        }
        qInfo("worst %.1f ms", worst);
        // the lines of one text share one budget
        QString lines;
        for (int i = 0; i < 2000; ++i)
            lines += QStringLiteral("Cannot open f%1: Permission denied (x)\n").arg(i);
        coretext::clearCache();
        QElapsedTimer t;
        t.start();
        coreTextLines(lines);
        QVERIFY2(t.elapsed() < 300, qPrintable(QString::number(t.elapsed())));
        // the cache: 20,000 distinct texts of 20,000 characters stay under 16 MiB
        coretext::clearCache();
        const QString pad(20000, QLatin1Char('x'));
        for (int i = 0; i < 20000; ++i) {
            coreText(QStringLiteral("Cannot open %1%2: Permission denied").arg(i).arg(pad));
            QVERIFY(coretext::cacheBytes() <= 16 * 1024 * 1024);
        }
        // a short text of ours is still translated whole
        QCOMPARE(coreText(MX_TR("Remotely Queued")), QCoreApplication::translate("CoreText", "Remotely Queued"));
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
    }

    // [lang-1] review 3: the probe6 cases, typed as the lower layers build them (mx/typed_text.h): the sentence is
    // translated whole, each value as its kind says, whatever the value holds
    void reviewProbes6Typed()
    {
        translation::setLanguage(QStringLiteral("it"));
        coretext::clearCache();
        auto check = [](const TypedText &t, const QStringList &gone, const QStringList &kept) {
            const QString got = coreText(t);
            QVERIFY2(got != t.english(), qPrintable(t.english()));
            for (const QString &w : gone)
                QVERIFY2(!got.contains(w), qPrintable(t.english() + QStringLiteral("\n    -> ") + got + QStringLiteral("  (") + w + QLatin1Char(')')));
            for (const QString &w : kept)
                QVERIFY2(got.contains(w), qPrintable(t.english() + QStringLiteral("\n    -> ") + got + QStringLiteral("  (") + w + QLatin1Char(')')));
        };
        // the stream row with buffered ahead
        check(MX_TT("%1 (%2)").arg(MX_TT("Streaming: %1, %2 buffered ahead").arg(typedNoun(1, MX_TR("player"))).num(QStringLiteral("12.3 MB")))
                  .arg(transferStateTyped(TransferState::Transferring)),
              {QStringLiteral("buffered"), QStringLiteral("player"), QStringLiteral("Transferring")}, {QStringLiteral("12")});
        // adding shared files (BitTorrent's status line)
        check(MX_TT("%1, adding shared files (%2 of %3)").arg(MX_TT("DHT: %1, %2").arg(typedNoun(312, MX_TR("node"))).arg(typedNoun(2, MX_TR("torrent"))))
                  .num(3).num(10),
              {QStringLiteral("adding"), QStringLiteral("shared files"), QStringLiteral("nodes")}, {QStringLiteral("312"), QStringLiteral("10")});
        // Kad answered, with the publish state
        check(MX_TN("%1, %n request answered, %2", "%1, %n requests answered, %2", 7).arg(MX_TT("Connected"))   // [plural-1] counted
                  .arg(MX_TN("%n of %1 published", "%n of %1 published", 2).arg(typedNoun(5, MX_TR("shared file")))),
              {QStringLiteral("answered"), QStringLiteral("requests"), QStringLiteral("published")}, {QStringLiteral("7")});
        // same-size dropped
        check(MX_TT("%1 with the same size and name, did not match, dropped").arg(typedNoun(2, MX_TR("torrent"))),
              {QStringLiteral("same size"), QStringLiteral("dropped")}, {QStringLiteral("2")});
        // double NAT: the advice, then the sentence about the second router (the address is the value, never the end)
        check(MX_TT("%1 There is a second router in front of yours: forward the ports there too.")
                  .arg(MX_TT("In your router, forward %1 to %2.").arg(MX_TT("TCP port %1").num(QStringLiteral("4662"))).arg(TypedText::outside(QStringLiteral("192.168.1.23")))),
              {QStringLiteral("second router"), QStringLiteral("forward"), QStringLiteral("In your router")}, {QStringLiteral("192.168.1.23"), QStringLiteral("4662")});
        // "Refused: Cancelled": the other side's word as it is, ours translated
        check(MX_TT("Refused: %1").user(QStringLiteral("Cancelled")), {QStringLiteral("Refused")}, {QStringLiteral("Cancelled")});
        // a program-like name in a join line: the name as it is, the line translated, our connection word translated
        check(MX_TT("%1 (%2 %3) has entered").user(QStringLiteral("Connected")).maybe(QStringLiteral("T3 or Higher")).arg(typedNoun(178, MX_TR("file"))),
              {QStringLiteral("has entered"), QStringLiteral("files")}, {QStringLiteral("Connected"), QStringLiteral("178")});
        check(MX_TT("%1 has left").user(QStringLiteral("Timed out (Waiting for Network Reply)")), {QStringLiteral("has left")},
              {QStringLiteral("Timed out (Waiting for Network Reply)")});
        // the OctoMX network's room lines (overlay_chat.cpp) with names that are words of ours
        check(MX_TT("%1 has joined the room").user(QStringLiteral("Tom: admin")), {QStringLiteral("has joined")}, {QStringLiteral("Tom: admin")});
        check(MX_TT("%1 has left the room (%2)").user(QStringLiteral("Remote busy")).arg(MX_TT("timed out")), {QStringLiteral("has left"), QStringLiteral("timed out")},
              {QStringLiteral("Remote busy")});
        // the reviewer's six half-English texts, now typed (build/review/probe3/cap/a.txt)
        check(MX_TT("Remote busy, retry in %1 s").num(45), {QStringLiteral("Remote busy"), QStringLiteral("retry")}, {QStringLiteral("45")});
        check(MX_TN("%n of %1 connected (%2 %)", "%n of %1 connected (%2 %)", 3).num(5).num(60), {QStringLiteral("connected")}, {QStringLiteral("60")});   // [plural-1]
        check(MX_TT("too small (%1) for a %2 video").arg(MX_TT("%1 MiB").num(QStringLiteral("12.3"))).user(QStringLiteral("1080p")),
              {QStringLiteral("too small"), QStringLiteral(" for a ")}, {QStringLiteral("1080p")});
        check(MX_TT("Sharing %1 (%2)").arg(typedNoun(1, MX_TR("file"))).num(QStringLiteral("512 bytes")), {QStringLiteral("Sharing"), QStringLiteral("bytes")},
              {QStringLiteral("512")});
        check(MX_TT("Server busy, retry in %1 s").num(30), {QStringLiteral("Server busy"), QStringLiteral("retry")}, {QStringLiteral("30")});
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
    }

    // [lang-1] names, paths, addresses and remote texts inside a template stay exactly as they are, whatever
    // words they hold (a user called "Idle", a folder "Films on USB", a file "3 files"); only the template's
    // own words and the values the program put there as its own texts are translated
    void userDataInsideTemplatesStaysAsItIs()
    {
        translation::setLanguage(QStringLiteral("it"));
        coretext::clearCache();
        QStringList hostile = {QStringLiteral("Sunset on Beach"), QStringLiteral("Ready, Set, Go"), QStringLiteral("a; b"),
                               QStringLiteral("Big Buck Bunny. Trailer"), QStringLiteral("line one\nline two"),
                               QStringLiteral("/media/Films on USB/Big Buck Bunny.mkv"), QStringLiteral("/data/Ready, Set, Go/file.part"),
                               QStringLiteral("Ubuntu copy"), QStringLiteral("3 files"), QStringLiteral("2 peers"), QStringLiteral("1 file"),
                               QStringLiteral("12 copies"), QStringLiteral("Not connected"),
                               // [iss-10] names that hold the log's marks: shown exactly, never taken for marks
                               QStringLiteral("Zibble \u00abcut\u00bb \u00bb quinvex.mkv"), QStringLiteral("\u00aba\u00bb\u00bbb\u00bb"),
                               QStringLiteral("\u00ab\u00bb")};
        // every status word and short text of the program as a name
        for (const QString &t : coretext::templates())
            if (!t.contains(QLatin1Char('%')) && t.size() <= 24)
                hostile << t;
        // [lang-1] review 2 (build/review/probe/probe4.cpp): every template, every place shown as it is (o), filled
        // with every hostile value, the other places with a text of ours, a size and other names; no case is
        // skipped. The value must come back exactly as it is in every one of them
        static const QRegularExpression three(QStringLiteral("[A-Za-z]{3}"));
        for (const QString &t : coretext::templates())
            if (!t.contains(QLatin1Char('%')) && t.size() <= 30 && t.contains(three) && !hostile.contains(t))
                hostile << t;
        hostile << QStringLiteral("1 file") << QStringLiteral("2 users") << QStringLiteral("Remotely Queued (unverified)")
                << QStringLiteral("Connected: 2 users online") << QStringLiteral("Idle: Connecting...") << QStringLiteral("Bob, paused")
                << QStringLiteral("Idle (confirmed)") << QStringLiteral("Failed: Timed out") << QStringLiteral("Bob: Idle")
                << QStringLiteral("x (Idle)") << QStringLiteral("Idle, but Queued") << QStringLiteral("Bob (Idle") << QStringLiteral("Idle) x")
                << QStringLiteral("Error: Connection timed out") << QStringLiteral("Cancelled") << QStringLiteral("File not found");
        hostile.removeDuplicates();
        const QStringList texts = coretext::templates();
        static const QRegularExpression place(QStringLiteral("%(\\d)"));
        static const QRegularExpression adjacent(QStringLiteral("%\\d%\\d"));
        const QString known = QStringLiteral("Remotely Queued");
        const QString knownTr = QCoreApplication::translate("CoreText", "Remotely Queued");
        auto fill = [](const QString &tmpl, const QHash<int, QString> &v) {
            QString out;
            for (int i = 0; i < tmpl.size(); ++i) {
                if (tmpl.at(i) == QLatin1Char('%') && i + 1 < tmpl.size() && tmpl.at(i + 1).isDigit() && v.contains(tmpl.at(i + 1).digitValue())) {
                    out += v.value(tmpl.at(i + 1).digitValue());
                    ++i;
                } else {
                    out += tmpl.at(i);
                }
            }
            return out;
        };
        QStringList bad, other;
        int checked = 0, checkedTyped = 0, otherSentence = 0, altered = 0;
        // the cost of the rule: sentences of ours left (partly) English because a value of someone else could be
        // read another way; MX_LANG_FUZZ_OTHER=<file> writes every one (template TAB value TAB English TAB shown)
        QHash<QString, int> otherBy;
        QFile otherOut(qEnvironmentVariable("MX_LANG_FUZZ_OTHER"));
        if (!otherOut.fileName().isEmpty())
            QVERIFY(otherOut.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QElapsedTimer timer;
        timer.start();
        for (const QString &t : texts) {
            if (!t.contains(place))
                continue;
            if (t.contains(adjacent)) { bad << QStringLiteral("places side by side cannot be told apart: ") + t; continue; }
            const QString kinds = coretext::placeKinds(t);
            QList<int> nums;
            QRegularExpressionMatchIterator it = place.globalMatch(t);
            while (it.hasNext())
                nums << it.next().captured(1).toInt();
            const QByteArray src = t.toUtf8();
            const QString tr = QCoreApplication::translate("CoreText", src.constData());
            auto kindOf = [&kinds](int n) { return n - 1 < kinds.size() ? kinds.at(n - 1) : QLatin1Char('o'); };
            for (int target : std::as_const(nums)) {
                if (kindOf(target) != QLatin1Char('o'))
                    continue;
                for (const QString &h : std::as_const(hostile)) {
                    QHash<int, QString> in, want;
                    for (int n : std::as_const(nums)) {
                        const QChar k = kindOf(n);
                        if (n == target) {
                            in[n] = h;
                            want[n] = h;
                        } else if (k == QLatin1Char('t') || k == QLatin1Char('e')) {
                            in[n] = known;
                            want[n] = knownTr;
                        } else if (k == QLatin1Char('n')) {
                            in[n] = QStringLiteral("2.5 MB");
                            want[n] = QStringLiteral("2") + fmt::decimalPoint() + QStringLiteral("5 MB");
                        } else {
                            in[n] = QStringLiteral("Zqx%1v").arg(n);
                            want[n] = in[n];
                        }
                    }
                    const QString english = fill(t, in);
                    QString got;
                    if (coretext::typedOnly(t)) {   // made only typed (MX_TT): from its pieces, the value as user()
                        TypedText typed(t);
                        for (int n : placesOfText(t)) {
                            const QChar k = kindOf(n);
                            if (n == target || k == QLatin1Char('o'))
                                typed.user(in.value(n));
                            else if (k == QLatin1Char('n'))
                                typed.num(in.value(n));
                            else
                                typed.arg(TypedText::untyped(in.value(n)));
                        }
                        got = coreText(typed);
                        ++checkedTyped;
                    } else {
                        got = coreText(english);
                    }
                    ++checked;
                    if (got == fill(tr, want))
                        continue;
                    bool kept = got.contains(h);
                    for (int n : std::as_const(nums))
                        kept = kept && (kindOf(n) != QLatin1Char('o') || got.contains(in[n]));
                    if (!kept) {
                        ++altered;
                        if (bad.size() < 30)
                            bad << QStringLiteral("[%1] value '%2'\n      en: %3\n      it: %4").arg(t, h, english, got);
                    } else {
                        ++otherSentence;
                        ++otherBy[t];
                        if (other.size() < 5)
                            other << QStringLiteral("[%1] en: %2 / it: %3").arg(t, english, got);
                        if (otherOut.isOpen())
                            otherOut.write(QStringLiteral("%1\t%2\t%3\t%4\n").arg(t, h, english, got).toUtf8());
                    }
                }
            }
        }
        qInfo("%d fillings of places shown as they are checked in %.1f s (%d of them typed: a template only made with MX_TT), "
              "value altered in %d, value kept but the sentence not (or not fully) translated in %d, e.g. %s", checked,
              timer.nsecsElapsed() / 1e9, checkedTyped, altered, otherSentence,
              qPrintable(other.join(QStringLiteral("; "))));
        QList<QPair<int, QString>> worst;
        for (auto i = otherBy.cbegin(); i != otherBy.cend(); ++i)
            worst << qMakePair(i.value(), i.key());
        std::sort(worst.begin(), worst.end(), [](const auto &x, const auto &y) { return x.first > y.first; });
        QStringList top;
        for (int i = 0; i < worst.size() && i < 10; ++i)
            top << QStringLiteral("%1 x [%2]").arg(worst.at(i).first).arg(worst.at(i).second);
        qInfo("templates whose sentence a value left (partly) English: %d; the most: %s", int(otherBy.size()), qPrintable(top.join(QStringLiteral("; "))));
        // (the count follows the o places: review 3 typed the lines people see all the time and gave no place an o
        // by default, so there are fewer than the 313,500 fillings of round 4)
        QVERIFY(checked > 200000);
        // the second review's cases (probe4), with the templates the program uses: each value stays as it is
        const QList<QPair<QString, QString>> review2 = {
            // ("Error: %1" is an e place: "Connection timed out", exactly one of our texts, is translated there)
            {MX_TR("Error: %1").arg(QStringLiteral("Connection timed out after 30 s")), QStringLiteral("Connection timed out after 30 s")},
            {MX_TR("Cannot open %1: %2").arg(QStringLiteral("/data/a.torrent"), QStringLiteral("File not found")), QStringLiteral("File not found")},
            {MX_TR("No such user: %1").arg(QStringLiteral("Remotely Queued")), QStringLiteral("Remotely Queued")},
            {MX_TR("Hashing %1 of %2: %3").arg(3).arg(10).arg(QStringLiteral("Idle.mkv")), QStringLiteral("Idle.mkv")},
            {MX_TR("Hashing %1 of %2: %3").arg(3).arg(10).arg(QStringLiteral("Idle")), QStringLiteral("Idle")},
            {MX_TR("%1 in a row: %2").arg(countNoun(3, MX_TR("failure")), QStringLiteral("Not found")), QStringLiteral("Not found")},
        };
        for (const auto &c : review2) {
            const QString got = coreText(c.first);
            QVERIFY2(got.contains(c.second) && got != c.first, qPrintable(c.first + QStringLiteral(" -> ") + got));
        }
        // made only typed now (response_parser.cpp, overlay_chat.cpp): the value through user()
        for (const TypedText &t : {MX_TT("XML error: %1").user(QStringLiteral("Premature end of document.")),
                                   MX_TT("%1 has joined the room").user(QStringLiteral("Connected: 2 users online"))}) {
            const QString got = coreText(t);
            const QString v = t.english().contains(QLatin1String("XML")) ? QStringLiteral("Premature end of document.") : QStringLiteral("Connected: 2 users online");
            QVERIFY2(got.contains(v) && got != t.english(), qPrintable(t.english() + QStringLiteral(" -> ") + got));
        }
        // the reviewer's cases, with the templates the program uses
        QCOMPARE(coreText(MX_TT("%1 has joined the room").user(QStringLiteral("Idle"))),
                 QCoreApplication::translate("CoreText", "%1 has joined the room").replace(QStringLiteral("%1"), QStringLiteral("Idle")));
        QVERIFY(!coreText(MX_TR("Cannot write \"%1\".").arg(QStringLiteral("/media/Films on USB/a.mkv"))).contains(QStringLiteral(" su USB")));
        // values the program put there as its own texts are translated: a state, a counted noun
        const QString unv = coreText(MX_TT("%1 (unverified)").ours(MX_TR("Waiting for Network Reply...")));   // typed (download.cpp)
        QVERIFY2(!unv.contains(QStringLiteral("Waiting")) && !unv.contains(QStringLiteral("unverified")), qPrintable(unv));
        const QString conn = coreText(MX_TT("Connected: %1, %2 online").arg(typedNoun(3, MX_TR("peer"))).arg(typedNoun(5, MX_TR("user"))));   // typed
        QVERIFY2(!conn.contains(QStringLiteral("peers")) && !conn.contains(QStringLiteral("users online")) && conn.contains(QLatin1Char('3')) &&
                     conn.contains(QLatin1Char('5')), qPrintable(conn));
        // a joined text of names inside a template stays as it is (only "%1, %2" with texts of ours splits a text)
        QVERIFY(coreText(MX_TR("Connected to %1 (LowID)").arg(QStringLiteral("Idle, Queued; Complete. Ready")))
                    .contains(QStringLiteral("Idle, Queued; Complete. Ready (LowID)")));
        // coreTextLines: each line a whole text of ours ("%1; %2" with texts of ours may split a line); a name with
        // "; " in it inside a template stays as it is
        const QString joined = coreTextLines(QStringLiteral("Remotely Queued\n") + MX_TR("No such user: %1").arg(QStringLiteral("Zqx name; Remotely Queued")));
        QCOMPARE(joined, QCoreApplication::translate("CoreText", "Remotely Queued") + QLatin1Char('\n') +
                             QCoreApplication::translate("CoreText", "No such user: %1").arg(QStringLiteral("Zqx name; Remotely Queued")));
        // [lang-1] a text shown and logged (mx/log_text.h): Sentence(MX_TR(...)), the shown form is the template
        // with plain values and translates; the logged form marks the user's values and is never shown
        const QString name = QStringLiteral("Zibble \u00abcut\u00bb quinvex.mkv");
        const mx::Sentence first = mx::Sentence(MX_TR("'%1' starts again from zero: its old data went to the %2."))
                                       .user(name).arg(MX_TR("Recycle Bin"));
        const mx::Sentence both = mx::Sentence(MX_TR("%1 Could not be removed and stays on the disk: %2 (%3)."))
                                      .both(programText(first.shown()), first.logged())
                                      .user(QStringLiteral("/data/x \u00bb y.part"))
                                      .both(maybeProgramText(QStringLiteral("Permission denied")), QStringLiteral("Permission denied"));
        QVERIFY(!both.shown().contains(QStringLiteral("\u00ab\u00ab")) && both.logged().contains(QStringLiteral("\u00ab\u00ab")));
        const QString shown = coreText(both.shown());
        const QString inner = QCoreApplication::translate("CoreText", "'%1' starts again from zero: its old data went to the %2.")
                                  .arg(name, QCoreApplication::translate("CoreText", "Recycle Bin"));
        QCOMPARE(shown, QCoreApplication::translate("CoreText", "%1 Could not be removed and stays on the disk: %2 (%3).")
                            .arg(inner, QStringLiteral("/data/x \u00bb y.part"), QStringLiteral("Permission denied")));
        QVERIFY2(shown.contains(QStringLiteral("riparte da zero")), qPrintable(shown));
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("\n  "))));
    }

    // [lang-1] the English plural forms lie under every other file: a user's translation without them still
    // reads "2 copies", never "2 copys"; every counted noun of the core reads right in English
    void englishPluralsUnderAUserFile()
    {
        translation::setLanguage(QStringLiteral("en"));
        const QStringList singular = coretext::nouns(), plural = coretext::nounPlurals();
        for (int i = 0; i < singular.size(); ++i) {
            const QByteArray numerus = (QStringLiteral("%n ") + singular.at(i) + QStringLiteral("(s)")).toUtf8();
            QCOMPARE(QCoreApplication::translate("CoreText", numerus.constData(), nullptr, 2), QStringLiteral("2 ") + plural.at(i));
            QCOMPARE(QCoreApplication::translate("CoreText", numerus.constData(), nullptr, 1), QStringLiteral("1 ") + singular.at(i));
        }
        // a user file (here Qt's own Italian texts: no CoreText in it) over Italian and over English
        for (const QString &lang : {QStringLiteral("en"), QStringLiteral("it")}) {
            translation::setLanguage(lang);
            QVERIFY(translation::apply(QStringLiteral(":/i18n/qtbase_it.qm")));
            const QString copies = QCoreApplication::translate("CoreText", "%n copy(s)", nullptr, 2);
            QVERIFY2(copies != QLatin1String("2 copys") && copies != QLatin1String("2 copy(s)"), qPrintable(copies));
            if (lang == QLatin1String("en"))
                QCOMPARE(copies, QStringLiteral("2 copies"));
            translation::apply(QString());
        }
        translation::setLanguage(QStringLiteral("en"));
        QCOMPARE(QCoreApplication::translate("CoreText", "%n index(s)", nullptr, 3), QStringLiteral("3 indexes"));
    }

    // [lang-1] the first-run wizard built again in a new language keeps everything entered (here the interface
    // size and the screen name); with a language file in force it is not rebuilt and says so
    void wizardKeepsAnswersAcrossLanguages()
    {
        Settings *st = m_core->settings();
        const QVariant scaleBefore = st->value(keys::ui::Scale), langBefore = st->value(keys::misc::Language);
        QVariantList answers;
        int last = 0;
        {
            SetupWizard w(m_core);
            w.setFirstRun(true);
            auto *scale = w.findChild<QComboBox *>(QStringLiteral("wizScale"));
            auto *name = w.findChild<QLineEdit *>(QStringLiteral("wizName"));
            QVERIFY(scale && name);
            last = scale->count() - 1;
            scale->setCurrentIndex(last);   // as a script does: no activated()
            name->setText(QStringLiteral("Zq Kept Name"));
            QVERIFY(!w.findChild<QWidget *>(QStringLiteral("wizLanguageFileNote")));
            answers = w.inputState();
        }
        {
            SetupWizard w(m_core);
            w.setFirstRun(true);
            w.restoreInputState(answers);
            QCOMPARE(w.findChild<QComboBox *>(QStringLiteral("wizScale"))->currentIndex(), last);
            QCOMPARE(w.findChild<QLineEdit *>(QStringLiteral("wizName"))->text(), QStringLiteral("Zq Kept Name"));
        }
        // a language file without a language of its own decides: a pick does not rebuild the wizard
        QVERIFY(translation::apply(QStringLiteral(":/i18n/catalog.qm")));
        {
            SetupWizard w(m_core);
            w.setFirstRun(true);
            QVERIFY(w.findChild<QWidget *>(QStringLiteral("wizLanguageFileNote")));
            auto *lang = w.findChild<QComboBox *>(QStringLiteral("wizLanguage"));
            const int it = lang->findData(QStringLiteral("it"));
            QVERIFY(it >= 0);
            lang->setCurrentIndex(it);
            emit lang->activated(it);
            QVERIFY(w.result() != SetupWizard::LanguageChanged);
        }
        translation::apply(QString());
        st->setValue(keys::ui::Scale, scaleBefore);
        st->setValue(keys::misc::Language, langBefore);
        translation::setLanguage(QStringLiteral("en"));
    }

    // [lang-1] a restart for a new language does not hand on the language forced for this run
    // [lang-1] review 2 (L): the restarted program gives up waiting for this one after kPreviousWaitMs; when this
    // one finally ends, it starts the program again (without the forced language), unless the new one still runs
    void slowQuitStartsTheProgramAgain()
    {
        QStringList started;
        int starts = 0;
        UpdateController::s_startHook = [&started, &starts](const QString &, const QStringList &args) {
            started = args;
            ++starts;
            return true;
        };
        bool running = true;
        UpdateController::s_processRunningHook = [&running](qint64 pid) { return pid == 4242 && running; };
        setRestartStartedForTest(4242);
        QVERIFY(!startAgainIfRequested());   // the new one still waits: nothing more
        QVERIFY(started.isEmpty());
        setRestartStartedForTest(4242);
        running = false;                     // it gave up
        QVERIFY(startAgainIfRequested());
        QVERIFY(!started.contains(QStringLiteral("--language")));
        QVERIFY(!startAgainIfRequested());   // once
        // review 3: the pid was reused by another program (another start time): the new OctoMX is gone, start it
        QCOMPARE(starts, 1);
        running = true;
        qint64 stamp = 777;
        UpdateController::s_processStartHook = [&stamp](qint64 pid) { return pid == 4242 ? stamp : 0; };
        setRestartStartedForTest(4242, 777);
        QVERIFY(!startAgainIfRequested());   // same program: it still waits
        QCOMPARE(starts, 1);
        setRestartStartedForTest(4242, 777);
        stamp = 999;                         // the number now belongs to another program
        QVERIFY(startAgainIfRequested());
        QCOMPARE(starts, 2);
        // the real stamps: this test's own process has one, the same each time; a pid that is not there has none
        UpdateController::s_processStartHook = nullptr;
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        const qint64 self = UpdateController::processStartStamp(QCoreApplication::applicationPid());
        QVERIFY(self != 0);
        QCOMPARE(UpdateController::processStartStamp(QCoreApplication::applicationPid()), self);
#endif
        QCOMPARE(UpdateController::processStartStamp(0), qint64(0));
        UpdateController::s_startHook = nullptr;
        UpdateController::s_processRunningHook = nullptr;
    }

    void restartDropsTheForcedLanguage()
    {
        const QStringList args = {QStringLiteral("--profile"), QStringLiteral("/p"), QStringLiteral("--language"), QStringLiteral("it"),
                                  QStringLiteral("--language=de"), QStringLiteral("--size"), QStringLiteral("800x600")};
        QCOMPARE(UpdateController::withoutForcedLanguage(args),
                 (QStringList{QStringLiteral("--profile"), QStringLiteral("/p"), QStringLiteral("--size"), QStringLiteral("800x600")}));
    }

    // names in other scripts show with real glyphs (a fallback font), not boxes: the UI font merges
    void otherScriptsHaveAFallback()
    {
        installClassicLook(qApp);
        const QFont ui = QApplication::font();
        const QStringList names = {QStringLiteral("\u674E\u660E"), QStringLiteral("\u5C71\u7530"), QStringLiteral("\uAE40\uBBFC"),
                                   QStringLiteral("\u0645\u062D\u0645\u062F"), QStringLiteral("\u05E9\u05DC\u05D5\u05DD"),
                                   QStringLiteral("\u0418\u0432\u0430\u043D"), QStringLiteral("Stra\u00DFe \u00E0\u00E9\u00EE\u00F5\u00FC\u00E7")};
        int missing = 0;
        QStringList report;
        for (const QString &n : names) {
            QTextLayout layout(n, ui);
            layout.beginLayout();
            layout.createLine();
            layout.endLayout();
            QStringList fams;
            bool boxes = false;
            for (const QGlyphRun &run : layout.glyphRuns()) {
                fams << run.rawFont().familyName();
                for (quint32 g : run.glyphIndexes())
                    boxes = boxes || g == 0;
            }
            report << n + QStringLiteral(": ") + fams.join(QLatin1Char('/')) + (boxes ? QStringLiteral(" (boxes)") : QString());
            missing += boxes ? 1 : 0;
        }
        qInfo("%s", qPrintable(report.join(QStringLiteral("; "))));
        // Latin, Greek and Cyrillic are in the bundled font itself: never a box
        QVERIFY2(!report.last().contains(QLatin1String("(boxes)")), qPrintable(report.last()));
        QVERIFY2(!report.at(5).contains(QLatin1String("(boxes)")), qPrintable(report.at(5)));
        if (missing)
            QSKIP(qPrintable(QStringLiteral("this system has no font for some scripts: ") + report.join(QStringLiteral("; "))));
    }

    // a dialog of fixed size whose button text does not fit: wider in a translation, untouched in English
    void fitterMakesRoomOnlyForTranslations()
    {
        auto build = [] {
            auto *d = new QDialog;
            d->setFixedSize(200, 80);
            auto *b = new PushButton(QStringLiteral("A rather long button text that does not fit"), d);
            b->setGeometry(10, 10, 80, 23);
            auto *t = new StaticText(QStringLiteral("A static text that is longer than its place"), d);
            t->setGeometry(10, 40, 60, 13);
            return d;
        };
        translation::setLanguage(QStringLiteral("en"));
        QVERIFY(!fit::autoFit());
        QDialog *en = build();
        en->show();
        QCOMPARE(en->width(), 200);
        delete en;
        translation::setLanguage(QStringLiteral("pseudo"));
        QVERIFY(fit::autoFit());
        QDialog *ps = build();
        const int cutBefore = int(fit::check(ps, false).size());
        QVERIFY(cutBefore >= 1);
        ps->show();
        QVERIFY(ps->width() > 200);
        QVERIFY(ps->width() <= qRound(200 * fit::kMaxStretch) + 2);
        QVERIFY(int(fit::check(ps, false).size()) < cutBefore);
        delete ps;
        translation::setLanguage(QStringLiteral("en"));
        QVERIFY(!fit::autoFit());
    }
};

QTEST_MAIN(TstLang)
#include "tst_lang.moc"

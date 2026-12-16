// SPDX-License-Identifier: GPL-3.0-or-later
// [lang-2a] The five other languages: Spanish, French, German, Brazilian Portuguese and Russian are shipped
// next to English and Italian (each with Qt's own translation, named in its own language, in one order in the
// Setup Wizard and in Settings), the system's language chooses one of them at the first start, Russian counts
// with its three plural forms, the bundled Tahoma draws Cyrillic (regular and bold, the Windows / Linux and the
// macOS copies), Cyrillic accelerators and names work, and the settings search finds a setting by a word of
// the language and by the English word in every language.
#include <memory>

#include <QtCore/QFile>
#include <QtCore/QProcess>
#include <QtCore/QTemporaryDir>
#include <QtCore/QXmlStreamReader>
#include <QtGui/QFontDatabase>
#include <QtGui/QGlyphRun>
#include <QtGui/QRawFont>
#include <QtGui/QTextLayout>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMainWindow>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMenuBar>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include "mock/mock_core.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "mx/ui_text.h"
#include "ui/dialogs/settings_binding.h"
#include "ui/dialogs/settings_dialog.h"
#include "ui/dialogs/settings_search.h"
#include "ui/dialogs/setup_wizard.h"
#include "ui/kit/colors.h"
#include "ui/kit/core_text.h"
#include "ui/dialogs/rename_dialog.h"
#include "ui/dialogs/settings_themes.h"
#include "ui/kit/fit_check.h"
#include "ui/kit/fit_layout.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/theme_manager.h"
#include "ui/kit/translation.h"
#include "ui/kit/widgets.h"
#include "ui/models/search_model.h"
#include "ui/main_window.h"

using namespace mx;
using namespace mx::ui;

namespace {

const QStringList kFive = {QStringLiteral("es"), QStringLiteral("fr"), QStringLiteral("de"), QStringLiteral("pt_BR"),
                           QStringLiteral("ru")};

// the Russian plural form of n: 0 one (1, 21, 101), 1 few (2-4, 22-24), 2 many (0, 5-20, 25, 111 ...)
int russianForm(int n)
{
    if (n % 10 == 1 && n % 100 != 11)
        return 0;
    if (n % 10 >= 2 && n % 10 <= 4 && (n % 100 < 12 || n % 100 > 14))
        return 1;
    return 2;
}

// the plural forms of one text of a .ts file
QStringList formsIn(const QString &tsPath, const QString &context, const QString &source)
{
    QFile f(tsPath);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QXmlStreamReader x(&f);
    QString ctx, src;
    QStringList forms;
    bool inMessage = false;
    while (!x.atEnd()) {
        x.readNext();
        if (x.isStartElement()) {
            if (x.name() == QLatin1String("name"))
                ctx = x.readElementText();
            else if (x.name() == QLatin1String("message")) {
                inMessage = true;
                src.clear();
                forms.clear();
            } else if (inMessage && x.name() == QLatin1String("source"))
                src = x.readElementText();
            else if (inMessage && x.name() == QLatin1String("numerusform"))
                forms << x.readElementText();
        } else if (x.isEndElement() && x.name() == QLatin1String("message")) {
            inMessage = false;
            if (ctx == context && src == source)
                return forms;
        }
    }
    return {};
}

QLineEdit *searchField(SettingsDialog &d)
{
    return d.findChild<QLineEdit *>(QStringLiteral("settingsFind"));
}

} // namespace

class TstLang2 : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    Core *m_core = nullptr;
    bool m_probe = false;

    Core *core()
    {
        if (!m_core) {
            MockOptions o;
            o.frozen = true;
            m_core = createMockCoreWithOptions(m_dir.filePath(QStringLiteral("profile")), o);
            Colors::instance()->attach(m_core->settings());
            m_core->start();
        }
        return m_core;
    }

private slots:
    // [small-611] the pseudo-language check takes a path for data, also one with spaces in its names; a word of ours
    // outside the [brackets] of a translation is still found
    void untranslatedPathRule()
    {
        for (const char *p : {"/home/quorvan/My Shared Files/Sample Show", "C:\\Users\\Quorvan\\My Music\\Incoming",
                              "\\\\zorblat-box\\Public Files\\Sample Set", "~/Shared Files", "Music\\Incoming Sample/Season",
                              "[Saved in:] /srv/Sample Files/Old Ones", "\"/home/quorvan/Sample Files\" [is shared]",
                              "[Folder] (D:\\Sample Files\\Old Ones)", "https://example.org/Sample/Files"})
            QVERIFY2(!fit::looksUntranslated(QString::fromUtf8(p)), p);
        for (const char *p : {"Shared Files", "[Saved in:] /srv/Sample Files\nClick here", "Open D:\\Files \"Sample\" now",
                              "Speed limit for uploads"})
            QVERIFY2(fit::looksUntranslated(QString::fromUtf8(p)), p);
    }
    void initTestCase()
    {
        m_probe = qEnvironmentVariableIsSet("MX_LANG2_PROBE_OUT");
        if (m_probe)
            return;
        QVERIFY(m_dir.isValid());
        installClassicLook(qApp);
        SettingsBinder::setMessageHook([](QWidget *, const QString &, const QString &) {});
        SettingsBinder::setAskHook([](QWidget *, const QString &, const QString &, int, int def) { return def; });
    }

    void cleanupTestCase()
    {
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
        SettingsBinder::setMessageHook({});
        SettingsBinder::setAskHook({});
        delete m_core;
        Colors::instance()->attach(nullptr);
    }

    // a child of systemLanguageFromTheEnvironment(): writes what the system language resolves to
    void systemLanguageProbe()
    {
        if (!m_probe)
            QSKIP("only as a child of systemLanguageFromTheEnvironment");
        QFile out(qEnvironmentVariable("MX_LANG2_PROBE_OUT"));
        QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write(translation::systemLanguage().toUtf8());
    }

    // English first, then the translations in the order of their codes, which is the order of their own names
    // (Deutsch, Español, Français, Italiano, Português (Brasil); Русский in its own script last), each with Qt's
    // own translation of the standard dialogs and the state of the translation for the list's tool tip
    void sevenLanguagesInOneOrder()
    {
        if (m_probe)
            QSKIP("probe run");
        const QList<QPair<QString, QString>> wanted = {
            {QStringLiteral("en"), QStringLiteral("English")},  {QStringLiteral("de"), QStringLiteral("Deutsch")},
            {QStringLiteral("es"), QStringLiteral("Español")},  {QStringLiteral("fr"), QStringLiteral("Français")},
            {QStringLiteral("it"), QStringLiteral("Italiano")}, {QStringLiteral("pt_BR"), QStringLiteral("Português (Brasil)")},
            {QStringLiteral("ru"), QStringLiteral("Русский")}};
        const QList<translation::Language> langs = translation::shippedLanguages();
        QCOMPARE(langs.size(), wanted.size());
        for (int i = 0; i < wanted.size(); ++i) {
            QCOMPARE(langs.at(i).code, wanted.at(i).first);
            QCOMPARE(langs.at(i).name, wanted.at(i).second);
            QCOMPARE(translation::languageName(wanted.at(i).first), wanted.at(i).second);
            if (i == 0)
                continue;
            QVERIFY2(QFile::exists(QStringLiteral(":/i18n/octomx_%1.qm").arg(wanted.at(i).first)), qPrintable(wanted.at(i).first));
            QVERIFY2(QFile::exists(QStringLiteral(":/i18n/qtbase_%1.qm").arg(wanted.at(i).first)), qPrintable(wanted.at(i).first));
            QVERIFY2(!translation::statusOf(wanted.at(i).first).isEmpty(), qPrintable(wanted.at(i).first));
            QCOMPARE(translation::resolve(wanted.at(i).first), wanted.at(i).first);
        }
        // Qt's own buttons in each language (qtbase_<lang>.qm is loaded with the language)
        const QHash<QString, QString> cancel = {{QStringLiteral("es"), QStringLiteral("Cancelar")},
                                                {QStringLiteral("fr"), QStringLiteral("Annuler")},
                                                {QStringLiteral("de"), QStringLiteral("Abbrechen")},
                                                {QStringLiteral("pt_BR"), QStringLiteral("Cancelar")},
                                                {QStringLiteral("ru"), QStringLiteral("Отмена")}};
        for (const QString &l : kFive) {
            QVERIFY(translation::setLanguage(l));
            QCOMPARE(translation::currentLanguage(), l);
            QMessageBox box(QMessageBox::Question, QStringLiteral("t"), QStringLiteral("t"), QMessageBox::Cancel);
            QString text = box.button(QMessageBox::Cancel)->text();
            text.remove(QLatin1Char('&'));
            QVERIFY2(text.compare(cancel.value(l), Qt::CaseInsensitive) == 0, qPrintable(l + QStringLiteral(": ") + text));
        }
        translation::setLanguage(QStringLiteral("en"));
    }

    // the Setup Wizard's first page and Settings > Appearance offer the same list
    void wizardAndSettingsListTheLanguages()
    {
        if (m_probe)
            QSKIP("probe run");
        QStringList codes;
        for (const translation::Language &l : translation::shippedLanguages())
            codes << l.code;
        auto listed = [](QComboBox *c) {
            QStringList out;
            for (int i = 0; i < c->count(); ++i)
                out << c->itemData(i).toString();
            return out;
        };
        {
            SetupWizard w(core());
            auto *c = w.findChild<QComboBox *>(QStringLiteral("wizLanguage"));
            QVERIFY(c);
            QCOMPARE(listed(c), QStringList{QStringLiteral("system")} + codes);
            QCOMPARE(c->itemText(c->findData(QStringLiteral("ru"))), QStringLiteral("Русский"));
            QCOMPARE(c->itemText(c->findData(QStringLiteral("pt_BR"))), QStringLiteral("Português (Brasil)"));
        }
        {
            SettingsDialog d(core(), nullptr);
            QVERIFY(d.showPage(QStringLiteral("appearance")));
            auto *c = d.findChild<QComboBox *>(QStringLiteral("set_misc_language"));
            QVERIFY(c);
            QCOMPARE(listed(c), QStringList{QStringLiteral("system")} + codes);
            QCOMPARE(c->itemText(c->findData(QStringLiteral("es"))), QStringLiteral("Español"));
            QCOMPARE(c->itemText(c->findData(QStringLiteral("fr"))), QStringLiteral("Français"));
            QCOMPARE(c->itemText(c->findData(QStringLiteral("de"))), QStringLiteral("Deutsch"));
            QVERIFY(!c->itemData(c->findData(QStringLiteral("de")), Qt::ToolTipRole).toString().isEmpty());
        }
    }

    // the first start follows the system: es_* Spanish, fr_* French, de_* German, pt_BR and every other
    // Portuguese Brazilian Portuguese, ru_* Russian, it_* Italian, anything else English
    void systemLanguageMapping_data()
    {
        QTest::addColumn<QStringList>("ui");
        QTest::addColumn<QString>("lang");
        auto row = [](const char *name, const QStringList &ui, const char *lang) {
            QTest::newRow(name) << ui << QString::fromLatin1(lang);
        };
        row("es-ES", {QStringLiteral("es-ES"), QStringLiteral("es")}, "es");
        row("es-MX", {QStringLiteral("es-MX")}, "es");
        row("es-419", {QStringLiteral("es-419"), QStringLiteral("es")}, "es");
        row("fr-FR", {QStringLiteral("fr-FR"), QStringLiteral("fr")}, "fr");
        row("fr-CA", {QStringLiteral("fr-CA")}, "fr");
        row("fr-BE", {QStringLiteral("fr-BE"), QStringLiteral("fr")}, "fr");
        row("de-DE", {QStringLiteral("de-DE"), QStringLiteral("de")}, "de");
        row("de-AT", {QStringLiteral("de-AT")}, "de");
        row("de-CH", {QStringLiteral("de-CH"), QStringLiteral("de")}, "de");
        row("pt-BR", {QStringLiteral("pt-BR"), QStringLiteral("pt")}, "pt_BR");
        row("pt-PT", {QStringLiteral("pt-PT"), QStringLiteral("pt")}, "pt_BR");
        row("pt-AO", {QStringLiteral("pt-AO")}, "pt_BR");
        row("pt", {QStringLiteral("pt")}, "pt_BR");
        row("ru-RU", {QStringLiteral("ru-RU"), QStringLiteral("ru")}, "ru");
        row("ru-UA", {QStringLiteral("ru-UA")}, "ru");
        row("ru-KZ", {QStringLiteral("ru-KZ"), QStringLiteral("ru")}, "ru");
        row("it-IT", {QStringLiteral("it-IT"), QStringLiteral("it")}, "it");
        row("it-CH", {QStringLiteral("it-CH")}, "it");
        row("en-US", {QStringLiteral("en-US"), QStringLiteral("en")}, "en");
        row("en-GB", {QStringLiteral("en-GB")}, "en");
        row("nl-NL", {QStringLiteral("nl-NL"), QStringLiteral("nl")}, "en");
        row("uk-UA", {QStringLiteral("uk-UA"), QStringLiteral("uk")}, "en");
        row("ja-JP", {QStringLiteral("ja-JP"), QStringLiteral("ja")}, "en");
        row("zh-Hans-CN", {QStringLiteral("zh-Hans-CN"), QStringLiteral("zh-Hans"), QStringLiteral("zh")}, "en");
        row("C", {QStringLiteral("C")}, "en");
        row("empty", {}, "en");
        // the order of preference: the first language OctoMX has wins, English when it comes first
        row("nl then de", {QStringLiteral("nl-NL"), QStringLiteral("de-DE")}, "de");
        row("en then ru", {QStringLiteral("en-US"), QStringLiteral("ru-RU")}, "en");
        row("ru then en", {QStringLiteral("ru-RU"), QStringLiteral("en-US")}, "ru");
    }
    void systemLanguageMapping()
    {
        if (m_probe)
            QSKIP("probe run");
        QFETCH(QStringList, ui);
        QFETCH(QString, lang);
        QCOMPARE(translation::languageFor(ui), lang);
    }

    // the same from the real environment of a process (Linux: LANG / LC_ALL / LANGUAGE; QLocale::system())
    void systemLanguageFromTheEnvironment()
    {
        if (m_probe)
            QSKIP("probe run");
#if !defined(Q_OS_LINUX)
        QSKIP("the system language comes from the environment only on Linux");
#else
        const QList<QPair<QString, QString>> cases = {
            {QStringLiteral("es_ES.UTF-8"), QStringLiteral("es")},    {QStringLiteral("es_AR.UTF-8"), QStringLiteral("es")},
            {QStringLiteral("fr_FR.UTF-8"), QStringLiteral("fr")},    {QStringLiteral("fr_CA.UTF-8"), QStringLiteral("fr")},
            {QStringLiteral("de_DE.UTF-8"), QStringLiteral("de")},    {QStringLiteral("de_AT.UTF-8"), QStringLiteral("de")},
            {QStringLiteral("pt_BR.UTF-8"), QStringLiteral("pt_BR")}, {QStringLiteral("pt_PT.UTF-8"), QStringLiteral("pt_BR")},
            {QStringLiteral("ru_RU.UTF-8"), QStringLiteral("ru")},    {QStringLiteral("ru_UA.UTF-8"), QStringLiteral("ru")},
            {QStringLiteral("it_IT.UTF-8"), QStringLiteral("it")},    {QStringLiteral("en_US.UTF-8"), QStringLiteral("en")},
            {QStringLiteral("nl_NL.UTF-8"), QStringLiteral("en")},    {QStringLiteral("C.UTF-8"), QStringLiteral("en")}};
        for (const auto &c : cases) {
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            for (const char *v : {"LC_ALL", "LC_MESSAGES", "LANGUAGE", "LC_CTYPE"})
                env.remove(QString::fromLatin1(v));
            env.insert(QStringLiteral("LANG"), c.first);
            const QString out = m_dir.filePath(QStringLiteral("probe.txt"));
            QFile::remove(out);
            env.insert(QStringLiteral("MX_LANG2_PROBE_OUT"), out);
            env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
            QProcess p;
            p.setProcessEnvironment(env);
            p.start(QCoreApplication::applicationFilePath(), {QStringLiteral("systemLanguageProbe")});
            QVERIFY(p.waitForFinished(60000));
            QFile f(out);
            QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(c.first + QStringLiteral(": ") + QString::fromUtf8(p.readAllStandardError())));
            QCOMPARE(QString::fromUtf8(f.readAll()) + QStringLiteral(" for ") + c.first, c.second + QStringLiteral(" for ") + c.first);
        }
#endif
    }

    // Russian has three plural forms (one, few, many): six counted texts at 0 1 2 5 11 21 22 25 101 111 read
    // with the form the rule asks for, compiled from the .ts file as the translator wrote them
    void russianPluralForms()
    {
        if (m_probe)
            QSKIP("probe run");
        QVERIFY(translation::setLanguage(QStringLiteral("ru")));
        coretext::clearCache();
        const QString ts = QStringLiteral(MX_LANG_SOURCE_DIR "/translations/octomx_ru.ts");
        struct Counted {
            const char *context, *source;
        };
        const Counted texts[] = {{"mx::ui::MainWindow", "%n file(s)"},
                                 {"mx::ui::SearchTab", "%n result(s)"},
                                 {"mx::ui::MainWindow", "%n user(s)"},
                                 {"mx::ui::BrowseWindow", "Started %n download(s)"},
                                 {"mx::ui::TrayController", "There are %n active downloads."},
                                 {"CoreText", "%n peer(s)"}};
        const int counts[] = {0, 1, 2, 5, 11, 21, 22, 25, 101, 111};
        for (const Counted &t : texts) {
            const QStringList forms = formsIn(ts, QString::fromLatin1(t.context), QString::fromLatin1(t.source));
            QVERIFY2(forms.size() == 3, t.source);
            for (const int n : counts) {
                const QString want = QString(forms.at(russianForm(n))).replace(QLatin1String("%n"), QString::number(n));
                const QString got = QString::fromLatin1(t.context) == QLatin1String("CoreText")
                                        ? coreText(countNoun(n, MX_TR("peer")))   // the core's counted noun, shown translated
                                        : QCoreApplication::translate(t.context, t.source, nullptr, n);
                QVERIFY2(got == want, qPrintable(QStringLiteral("%1 n=%2: %3, wanted %4").arg(QString::fromLatin1(t.source)).arg(n).arg(got, want)));
            }
        }
        // the words themselves, so that a rule wrongly applied by the .ts header would show
        QCOMPARE(QCoreApplication::translate("mx::ui::MainWindow", "%n file(s)", nullptr, 1), QStringLiteral("1 файл"));
        QCOMPARE(QCoreApplication::translate("mx::ui::MainWindow", "%n file(s)", nullptr, 22), QStringLiteral("22 файла"));
        QCOMPARE(QCoreApplication::translate("mx::ui::MainWindow", "%n file(s)", nullptr, 11), QStringLiteral("11 файлов"));
        QCOMPARE(QCoreApplication::translate("mx::ui::MainWindow", "%n file(s)", nullptr, 101), QStringLiteral("101 файл"));
        QCOMPARE(QCoreApplication::translate("mx::ui::MainWindow", "%n file(s)", nullptr, 111), QStringLiteral("111 файлов"));
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
    }

    // [lang-2b] the two theme questions (Install Theme, with the theme it replaces, and Keep This Theme?) are
    // modal and not in the fit detector's list: shown here in every language, checked by the same rules,
    // pictures in $MX_LANG2_SHOTS when it is set
    void themeQuestionsFitInEveryLanguage()
    {
        if (m_probe)
            QSKIP("probe run");
        core();
        themes::Manager *m = themes::Manager::instance();
        m->setProfileDir(m_dir.filePath(QStringLiteral("profile")));
        QString why;
        const QString file = m_dir.filePath(QStringLiteral("night.octotheme"));
        QVERIFY2(m->exportLook(file, QStringLiteral("Night Sky"), QStringLiteral("Ann Example"), &why), qPrintable(why));
        QString id;
        QStringList warnings;
        QVERIFY2(m->install(file, &id, &warnings, &why), qPrintable(why));   // the next install replaces it
        const QString shots = qEnvironmentVariable("MX_LANG2_SHOTS");
        QStringList bad;
        QString lang, what;
        bool seen = false;
        auto answer = [&] {
            QWidget *w = QApplication::activeModalWidget();
            if (!w || w->objectName() != QLatin1String("themeQuestion"))
                return false;
            seen = true;
            for (const fit::Finding &f : fit::check(w, false))
                if (f.kind != fit::Kind::Untranslated)   // the theme's name and author are values, not ours
                    bad << QStringLiteral("%1 %2: %3").arg(lang, what, f.describe());
            if (!shots.isEmpty()) {
                QDir().mkpath(shots);
                w->grab().save(QStringLiteral("%1/%2-%3.png").arg(shots, lang, what));
            }
            static_cast<QDialog *>(w)->reject();
            return true;
        };
        for (const QString &l : {QStringLiteral("es"), QStringLiteral("fr"), QStringLiteral("de"), QStringLiteral("pt_BR"),
                                 QStringLiteral("ru"), QStringLiteral("it"), QStringLiteral("en")}) {
            QVERIFY(translation::setLanguage(l));
            lang = l;
            for (const QString &w : {QStringLiteral("install"), QStringLiteral("keep")}) {
                what = w;
                seen = false;
                QTimer poll;
                QObject::connect(&poll, &QTimer::timeout, qApp, [&] {
                    if (answer())
                        poll.stop();
                });
                poll.start(20);
                if (w == QLatin1String("install")) {
                    askInstallTheme(nullptr, file);
                } else {
                    QVERIFY2(m->choose(QStringLiteral("modern-dark"), &why), qPrintable(why));
                    offerKeepTheme(nullptr, themes::classicId());
                }
                poll.stop();
                QVERIFY2(seen, qPrintable(l + QLatin1Char(' ') + w));
            }
            QVERIFY2(m->choose(themes::classicId(), &why), qPrintable(why));
        }
        translation::setLanguage(QStringLiteral("en"));
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
    }

    // [lang-2b] Rename's question (the name is taken: use the free one?) in every language: the real box of
    // renameDownload(), checked by the fit rules, pictures in $MX_LANG2_SHOTS when it is set
    void renameQuestionFitsInEveryLanguage()
    {
        if (m_probe)
            QSKIP("probe run");
        Core *c = core();
        QString id;
        for (const TransferInfo &t : c->transfers()->downloads())
            if (c->transfers()->canRenameDownload(t.id))
                id = t.id;
        QVERIFY(!id.isEmpty());
        const QString dir = m_dir.filePath(QStringLiteral("rename"));
        QVERIFY(QDir().mkpath(dir));
        for (const QString &f : {QStringLiteral("Big Buck Bunny.mkv"), QStringLiteral("Big Buck Bunny 1080p.mkv")}) {
            QFile out(dir + QLatin1Char('/') + f);
            QVERIFY(out.open(QIODevice::WriteOnly));
            out.write("x");
        }
        TransferInfo t = c->transfers()->transfer(id);
        t.name = QStringLiteral("Big Buck Bunny.mkv");
        t.savePath = dir + QLatin1Char('/') + t.name;
        const QString shots = qEnvironmentVariable("MX_LANG2_SHOTS");
        QStringList bad;
        for (const QString &l : {QStringLiteral("es"), QStringLiteral("fr"), QStringLiteral("de"), QStringLiteral("pt_BR"),
                                 QStringLiteral("ru"), QStringLiteral("it"), QStringLiteral("en")}) {
            QVERIFY(translation::setLanguage(l));
            int runs = 0;
            RenameDialog::s_execHook = [&](RenameDialog *d) {
                if (++runs > 1)
                    return int(QDialog::Rejected);   // back from "Another Name...": no rename
                d->edit()->setText(QStringLiteral("Big Buck Bunny 1080p.mkv"));
                return int(QDialog::Accepted);
            };
            bool seen = false;
            QTimer poll;
            QObject::connect(&poll, &QTimer::timeout, qApp, [&] {
                auto *b = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                if (!b)
                    return;
                poll.stop();
                seen = true;
                for (const fit::Finding &f : fit::check(b, false))
                    if (f.kind != fit::Kind::Untranslated)   // the file names are values
                        bad << QStringLiteral("%1: %2").arg(l, f.describe());
                if (!shots.isEmpty()) {
                    QDir().mkpath(shots);
                    b->grab().save(QStringLiteral("%1/%2-rename-taken.png").arg(shots, l));
                }
                b->button(QMessageBox::No)->click();
            });
            poll.start(20);
            QVERIFY(!rename::renameDownload(nullptr, c, t));
            poll.stop();
            RenameDialog::s_execHook = {};
            QVERIFY2(seen && runs == 2, qPrintable(l));
        }
        translation::setLanguage(QStringLiteral("en"));
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
    }

    // [lang-2b] a translation may put the places in another order (Russian "%1 x %2" -> "%2: %1", a count of
    // failures and their reason): the values follow their numbers, not their positions
    void reorderedPlacesFollowTheirNumbers()
    {
        if (m_probe)
            QSKIP("probe run");
        QVERIFY(translation::setLanguage(QStringLiteral("ru")));
        coretext::clearCache();
        const QString tr = QCoreApplication::translate("CoreText", "%1 x %2");
        QVERIFY2(tr.indexOf(QLatin1String("%2")) < tr.indexOf(QLatin1String("%1")), qPrintable(tr));   // still reordered
        const QString got = coreText(MX_TT("%1 x %2").num(3).arg(TypedText::either(QStringLiteral("Zqx reason"))));
        QCOMPARE(got, QString(tr).replace(QLatin1String("%1"), QStringLiteral("3")).replace(QLatin1String("%2"), QStringLiteral("Zqx reason")));
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
    }

    // [lang-3] the row of page buttons: a button whose text needs more than its even share takes the room from
    // the buttons that have spare room; the row keeps its length, and a row whose texts fit stays the classic one
    void pageRowSharesItsRoom()
    {
        using fit::shareRow;
        QCOMPARE(shareRow({50, 60, 70}, 80), (QList<int>{80, 80, 80}));             // every text fits: the classic row
        QCOMPARE(shareRow({50, 80, 70}, 80), (QList<int>{80, 80, 80}));             // a text that just fits
        QCOMPARE(shareRow({50, 100, 60, 70}, 80), (QList<int>{74, 100, 73, 73}));   // the others share the rest
        QCOMPARE(shareRow({79, 100, 60, 70}, 80), (QList<int>{79, 100, 71, 70}));   // never below a button's own need
        QCOMPARE(shareRow({50, 100, 97, 70}, 80), (QList<int>{53, 100, 97, 70}));   // two need more
        QCOMPARE(shareRow({50, 120, 130, 60}, 80), (QList<int>{50, 105, 105, 60})); // too long together: the long ones share
        QCOMPARE(shareRow({}, 80), QList<int>());
    }

    // the page buttons fit in all seven languages at 100, 125 and 150 % in the window sizes of 1,024, 1,280 and
    // 1,366 px wide screens (the first-run size, the fit detector's size, the whole screen; a scale the screen
    // does not allow is left out), and English keeps the classic even row to the pixel at every width
    void pageRowFitsInEveryLanguage()
    {
        if (m_probe)
            QSKIP("probe run");
        core();
        const double was = uiScale();
        struct Screen {
            int w, h;
        };
        const Screen screens[] = {{1024, 768}, {1280, 800}, {1366, 768}};
        QStringList bad;
        int checked = 0, shared = 0;
        for (const double f : {1.0, 1.25, 1.5}) {
            setUiScale(f);
            installClassicLook(qApp);
            for (const QString &l : {QStringLiteral("en"), QStringLiteral("it"), QStringLiteral("es"), QStringLiteral("fr"),
                                     QStringLiteral("de"), QStringLiteral("pt_BR"), QStringLiteral("ru")}) {
                QVERIFY(translation::setLanguage(l));
                auto mw = std::make_unique<MainWindow>(m_core);
                mw->show();
                QVERIFY(QTest::qWaitForWindowExposed(mw.get()));
                QList<int> widths;
                for (const Screen &sc : screens) {
                    if (f > maxScaleForArea(QSize(sc.w, sc.h - 40)))   // a work area above a 40-px task bar
                        continue;
                    widths << qMin(S(800), sc.w - S(8)) << qMin(S(1024), sc.w - S(8)) << sc.w;
                }
                const QStringList ids = {QStringLiteral("networks"), QStringLiteral("shared"), QStringLiteral("search"), QStringLiteral("transfers"),
                                         QStringLiteral("bandwidth"), QStringLiteral("chat"), QStringLiteral("hotlist")};
                for (const int want : std::as_const(widths)) {
                    const int w = qMax(want, mw->minimumWidth());
                    mw->resize(w, S(600));
                    QCoreApplication::processEvents();
                    QCOMPARE(mw->width(), w);
                    ++checked;
                    const QString at = QStringLiteral("%1 %2 % %3 px").arg(l).arg(qRound(f * 100)).arg(w);
                    for (const fit::Finding &x : fit::check(mw.get(), false))
                        if (x.kind == fit::Kind::Cut && x.widget && x.widget->objectName().startsWith(QLatin1String("btn_")))
                            bad << at + QStringLiteral(": ") + x.describe();
                    // the classic row: seven even buttons from x 2 to the end of the band
                    const int pitch = qBound(S(98), (w - S(2) - S(2)) / 7, S(154)), gap = S(4);
                    bool classic = true, anyNeedsMore = false;
                    for (int i = 0; i < ids.size(); ++i) {
                        const ThinButton *b = mw->pageButton(ids.at(i));
                        QVERIFY(b);
                        classic = classic && b->geometry() == QRect(S(2) + pitch * i, S(27), pitch - gap, S(21));
                        anyNeedsMore = anyNeedsMore || S(2) + S(16) + S(3) + b->fontMetrics().horizontalAdvance(b->text()) + uiLine() > pitch - gap;
                    }
                    QVERIFY2(classic || (l != QLatin1String("en") && anyNeedsMore), qPrintable(at + QStringLiteral(": not the classic row")));
                    shared += classic ? 0 : 1;
                    // the row ends where the classic one ends (the Help button above lines up with it)
                    QCOMPARE(mw->pageButton(ids.last())->geometry().right(), S(2) + pitch * 7 - gap - 1);
                }
            }
        }
        translation::setLanguage(QStringLiteral("en"));
        setUiScale(was);
        installClassicLook(qApp);
        qInfo("%d rows checked, %d of them shared out", checked, shared);
        QVERIFY(checked >= 7 * 21);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
    }

    // the case the fit run under wine found: Brazilian Portuguese at 150 % on a 1,280-px screen, the window the
    // program opens there at first (1,268 px): "Arquivos compartilhados" needs 151 px of text room, an even
    // share gives 142; the row now gives it what it needs and ends where it ended
    void brazilianSharedFilesAt150On1280()
    {
        if (m_probe)
            QSKIP("probe run");
        core();
        const double was = uiScale();
        setUiScale(1.5);
        installClassicLook(qApp);
        QVERIFY(translation::setLanguage(QStringLiteral("pt_BR")));
        {
            MainWindow mw(m_core);
            mw.show();
            QVERIFY(QTest::qWaitForWindowExposed(&mw));
            const int w = qMin(S(1024), 1280 - S(8));
            QCOMPARE(w, 1268);
            mw.resize(w, S(600));
            QCoreApplication::processEvents();
            const ThinButton *b = mw.pageButton(QStringLiteral("shared"));
            QCOMPARE(b->text(), QStringLiteral("Arquivos compartilhados"));
            const int textRoom = b->width() - S(2) - S(16) - S(3) - uiLine();
            const int need = b->fontMetrics().horizontalAdvance(b->text());
            const int pitch = (w - S(4)) / 7, evenRoom = pitch - S(4) - S(2) - S(16) - S(3) - uiLine();
            QVERIFY2(evenRoom < need, qPrintable(QStringLiteral("even %1, need %2").arg(evenRoom).arg(need)));   // the case is real
            QVERIFY2(textRoom >= need, qPrintable(QStringLiteral("has %1, needs %2").arg(textRoom).arg(need)));
            for (const fit::Finding &x : fit::check(&mw, false))
                QVERIFY2(!(x.widget && x.widget->objectName().startsWith(QLatin1String("btn_"))), qPrintable(x.describe()));
            QCOMPARE(mw.pageButton(QStringLiteral("hotlist"))->geometry().right(), S(2) + pitch * 7 - S(4) - 1);
        }
        translation::setLanguage(QStringLiteral("en"));
        setUiScale(was);
        installClassicLook(qApp);
    }

    // the bundled Tahoma has the Russian alphabet in regular and bold, and in the macOS copies; a Russian
    // sentence is drawn with it alone (no glyph from another font); what it lacks (arrows) comes from a fallback
    void tahomaDrawsCyrillic()
    {
        if (m_probe)
            QSKIP("probe run");
        QString alphabet;
        for (char16_t c = 0x410; c <= 0x44F; ++c)
            alphabet += QChar(c);
        alphabet += QChar(0x401);
        alphabet += QChar(0x451);
        // the copies in the source: tahoma / tahomabd for Windows and Linux, -mac for macOS (only one pair is built in)
        for (const char *file : {"tahoma.ttf", "tahomabd.ttf", "tahoma-mac.ttf", "tahomabd-mac.ttf"}) {
            const QRawFont raw(QStringLiteral(MX_LANG_SOURCE_DIR "/src/ui/res/fonts/") + QString::fromLatin1(file), 11);
            QVERIFY2(raw.isValid(), file);
            for (const QChar c : std::as_const(alphabet))
                QVERIFY2(raw.supportsCharacter(c), qPrintable(QString::fromLatin1(file) + QStringLiteral(" lacks ") + c));
        }
        // at run time: the application font (OctoMX Tahoma 8 pt), regular and bold
        const QString sentence = QStringLiteral("Скорость загрузки: Ёжик съел 25 файлов, ЩУКА");
        for (const bool bold : {false, true}) {
            QFont f = QApplication::font();
            f.setBold(bold);
            QVERIFY2(f.family().contains(QLatin1String("Tahoma")), qPrintable(f.family()));
            QTextLayout layout(sentence, f);
            layout.beginLayout();
            layout.createLine();
            layout.endLayout();
            const QList<QGlyphRun> runs = layout.glyphRuns();
            QVERIFY(!runs.isEmpty());
            for (const QGlyphRun &r : runs)
                QVERIFY2(r.rawFont().familyName().contains(QLatin1String("Tahoma")),
                         qPrintable(QStringLiteral("bold %1: %2").arg(bold).arg(r.rawFont().familyName())));
            QCOMPARE(QRawFont::fromFont(f).supportsCharacter(QChar(0x44F)), true);
        }
        // an arrow (in English texts too) is not in Tahoma: another font draws it, never a missing glyph box
        {
            QTextLayout layout(QStringLiteral("Настройки ▸ Внешний вид → 5"), QApplication::font());
            layout.beginLayout();
            layout.createLine();
            layout.endLayout();
            QStringList families;
            for (const QGlyphRun &r : layout.glyphRuns()) {
                families << r.rawFont().familyName();
                for (const quint32 g : r.glyphIndexes())
                    QVERIFY2(g != 0, qPrintable(r.rawFont().familyName()));
            }
            qInfo("arrow fallback: %s", qPrintable(families.join(QStringLiteral(", "))));
        }
    }

    // [lang-2a] the accelerator rule for Russian: a Cyrillic letter, as Windows and Qt's own Russian texts do.
    // Alt and that letter work in a menu bar and on a button, and Qt's own Russian buttons have one letter each.
    void cyrillicAcceleratorsWork()
    {
        if (m_probe)
            QSKIP("probe run");
#ifdef Q_OS_MACOS
        // [mac-1] macOS has no Alt mnemonics: Qt gives QKeySequence::mnemonic() an empty sequence there for every
        // script, Latin too; the Cyrillic accelerators are a Windows and Linux matter
        QSKIP("macOS has no Alt accelerators (QKeySequence::mnemonic is empty on macOS)");
#endif
        QMainWindow w;
        QMenu *file = w.menuBar()->addMenu(QStringLiteral("&Файл"));
        file->addAction(QStringLiteral("&Выход"));
        auto *central = new QWidget;
        auto *lay = new QVBoxLayout(central);
        auto *yes = new QPushButton(QStringLiteral("&Да"));
        lay->addWidget(yes);
        w.setCentralWidget(central);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QCOMPARE(QKeySequence::mnemonic(yes->text()), QKeySequence(Qt::ALT | Qt::Key(QChar(0x414).unicode())));
        QSignalSpy clicked(yes, &QPushButton::clicked);
        QTest::keyClick(&w, Qt::Key(QChar(0x414).unicode()), Qt::AltModifier);   // Alt+Д
        QTRY_COMPARE(clicked.count(), 1);
        QTest::keyClick(&w, Qt::Key(QChar(0x424).unicode()), Qt::AltModifier);   // Alt+Ф
        QTRY_VERIFY(file->isVisible());
        file->close();
        // Qt's own buttons in Russian (qtbase_ru.qm): different letters within one box
        QVERIFY(translation::setLanguage(QStringLiteral("ru")));
        QMessageBox box(QMessageBox::Question, QStringLiteral("t"), QStringLiteral("t"),
                        QMessageBox::Yes | QMessageBox::No | QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
        QSet<QChar> letters;
        for (QAbstractButton *b : box.buttons()) {
            const QChar k = fit::mnemonic(b->text());
            if (k.isNull())
                continue;
            QVERIFY2(!letters.contains(k), qPrintable(b->text()));
            letters.insert(k);
        }
        translation::setLanguage(QStringLiteral("en"));
    }

    // names in Cyrillic sort as the lists sort (case does not matter) and are found by the results filter
    void cyrillicNamesSort()
    {
        if (m_probe)
            QSKIP("probe run");
        SearchModel m;
        SearchProxy p;
        p.setSourceModel(&m);
        auto hit = [](const QString &key, const QString &name) {
            SearchHit h;
            h.key = key;
            h.fileName = name;
            h.size = 1000;
            SearchSource s;
            s.net = Net::Overlay;
            s.user.net = Net::Overlay;
            s.user.id = s.user.name = QStringLiteral("u") + key;
            s.connection = QStringLiteral("DSL");
            s.totalSlots = 1;
            h.sources = {s};
            return h;
        };
        m.applyHits({hit(QStringLiteral("1"), QStringLiteral("Яблоко.mp3")), hit(QStringLiteral("2"), QStringLiteral("арбуз.mp3")),
                     hit(QStringLiteral("3"), QStringLiteral("Банан.mp3")), hit(QStringLiteral("4"), QStringLiteral("вишня.mp3")),
                     hit(QStringLiteral("5"), QStringLiteral("Apple.mp3"))});
        p.sort(search::File, Qt::AscendingOrder);
        QStringList order;
        for (int r = 0; r < p.rowCount(); ++r)
            order << p.index(r, search::File).data().toString();
        QCOMPARE(order, (QStringList{QStringLiteral("Apple.mp3"), QStringLiteral("арбуз.mp3"), QStringLiteral("Банан.mp3"),
                                     QStringLiteral("вишня.mp3"), QStringLiteral("Яблоко.mp3")}));
        // the comparison the lists use: one case of a Cyrillic word equals the other
        QCOMPARE(QString::compare(QStringLiteral("ЁЖИК"), QStringLiteral("ёжик"), Qt::CaseInsensitive), 0);
    }

    // [lang-2a] the rule of the settings search words (settings_search.cpp, docs/TRANSLATING.md): in every
    // language a setting is found by a word of the language and by the English word; every word on the right
    // side of a translated line leads to a setting of that language
    void settingsSearchInEveryLanguage_data()
    {
        QTest::addColumn<QString>("lang");
        QTest::addColumn<QString>("word");
        QTest::addColumn<QString>("page");
        struct Row {
            const char *lang, *word, *page;
        };
        // five settings per language: the word of the language (as a user types it), then the English one
        const Row rows[] = {
            // Spanish
            {"es", "puerto", "connection/incoming"}, {"es", "port", "connection/incoming"},
            {"es", "oscuro", "appearance"},          {"es", "dark", "appearance"},
            {"es", "idioma", "appearance"},          {"es", "language", "appearance"},
            {"es", "velocidad", "throttle"},         {"es", "speed", "throttle"},
            {"es", "carpeta", "transfers"},          {"es", "folder", "transfers"},
            // French
            {"fr", "routeur", "connection/incoming"}, {"fr", "router", "connection/incoming"},
            {"fr", "sombre", "appearance"},           {"fr", "dark", "appearance"},
            {"fr", "langue", "appearance"},           {"fr", "language", "appearance"},
            {"fr", "vitesse", "throttle"},            {"fr", "speed", "throttle"},
            {"fr", "dossier", "transfers"},           {"fr", "folder", "transfers"},
            // German
            {"de", "router", "connection/incoming"},  {"de", "port", "connection/incoming"},
            {"de", "dunkel", "appearance"},           {"de", "dark", "appearance"},
            {"de", "sprache", "appearance"},          {"de", "language", "appearance"},
            {"de", "geschwindigkeit", "throttle"},    {"de", "speed", "throttle"},
            {"de", "ordner", "transfers"},            {"de", "folder", "transfers"},
            // Brazilian Portuguese
            {"pt_BR", "roteador", "connection/incoming"}, {"pt_BR", "router", "connection/incoming"},
            {"pt_BR", "escuro", "appearance"},            {"pt_BR", "dark", "appearance"},
            {"pt_BR", "idioma", "appearance"},            {"pt_BR", "language", "appearance"},
            {"pt_BR", "velocidade", "throttle"},          {"pt_BR", "speed", "throttle"},
            {"pt_BR", "pasta", "transfers"},              {"pt_BR", "folder", "transfers"},
            // Russian
            {"ru", "роутер", "connection/incoming"}, {"ru", "router", "connection/incoming"},
            {"ru", "темная", "appearance"},          {"ru", "dark", "appearance"},
            {"ru", "язык", "appearance"},            {"ru", "language", "appearance"},
            {"ru", "скорость", "throttle"},          {"ru", "speed", "throttle"},
            {"ru", "папка", "transfers"},            {"ru", "folder", "transfers"},
        };
        for (const Row &r : rows)
            QTest::newRow(qPrintable(QStringLiteral("%1 %2").arg(QString::fromLatin1(r.lang), QString::fromUtf8(r.word))))
                << QString::fromLatin1(r.lang) << QString::fromUtf8(r.word) << QString::fromLatin1(r.page);
    }
    void settingsSearchInEveryLanguage()
    {
        if (m_probe)
            QSKIP("probe run");
        QFETCH(QString, lang);
        QFETCH(QString, word);
        QFETCH(QString, page);
        QVERIFY(translation::setLanguage(lang));
        coretext::clearCache();
        {
            SettingsDialog d(core(), nullptr);
            QLineEdit *f = searchField(d);
            QVERIFY(f);
            f->setText(word);
            const QStringList pages = d.search()->pages();
            QVERIFY2(pages.contains(d.resolvePage(page)), qPrintable(word + QStringLiteral(": ") + pages.join(QLatin1Char(' '))));
            QVERIFY2(pages.size() < d.pageIds().size() / 2, qPrintable(QStringLiteral("%1: %2 pages").arg(word).arg(pages.size())));
            // the same in capitals (Cyrillic and accented letters fold too)
            f->setText(word.toUpper());
            QVERIFY2(d.search()->pages().contains(d.resolvePage(page)), qPrintable(word.toUpper()));
        }
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
    }

    // every word of a translated synonym line leads somewhere in that language (no word that finds nothing),
    // and the English lines stay in force under every translation
    void synonymLinesFollowTheRule()
    {
        if (m_probe)
            QSKIP("probe run");
        translation::setLanguage(QStringLiteral("en"));
        const auto english = SettingsSearch::synonymTable();
        QStringList all;
        const QStringList langs = qEnvironmentVariableIsSet("MX_LANG2_LANGS") ? qEnvironmentVariable("MX_LANG2_LANGS").split(QLatin1Char(',')) : kFive;
        for (const QString &l : langs) {
            QVERIFY(translation::setLanguage(l));
            coretext::clearCache();
            const auto table = SettingsSearch::synonymTable();
            for (const auto &e : english)
                QVERIFY2(table.contains(e), qPrintable(l + QStringLiteral(": English line lost: ") + e.first));
            SettingsDialog d(core(), nullptr);
            QStringList errors;
            for (const auto &s : table) {
                searchField(d)->setText(s.first);
                if (d.search()->pages().isEmpty())
                    errors << s.first;
                // a word that marks half of the window is noise (a too short stem, a word every page has); the
                // English lines reach at most 22 of 64 pages, "limit" in the translations 30
                if (d.search()->pages().size() >= d.pageIds().size() / 2)
                    errors << s.first + QStringLiteral(" finds %1 pages").arg(d.search()->pages().size());
                if (qEnvironmentVariableIsSet("MX_LANG2_SYNONYM_REPORT"))
                    qInfo("%s %s: %d pages", qPrintable(l), qPrintable(s.first), int(d.search()->pages().size()));
                for (const QString &to : s.second) {
                    searchField(d)->setText(to);
                    if (d.search()->pages().isEmpty())
                        errors << s.first + QStringLiteral(" -> ") + to;
                    if (qEnvironmentVariableIsSet("MX_LANG2_SYNONYM_REPORT"))
                        qInfo("%s %s -> %s: %d of %d pages", qPrintable(l), qPrintable(s.first), qPrintable(to),
                              int(d.search()->pages().size()), int(d.pageIds().size()));
                }
            }
            if (!errors.isEmpty())
                all << l + QStringLiteral(": ") + errors.join(QStringLiteral(", "));
            errors.clear();
            // the right side of a translated line: beginnings (three letters or more) of words that the translated
            // pages themselves show, not words found only through the English texts
            QString shown = QStringLiteral(" ");
            static const QRegularExpression gaps(QStringLiteral("[^\\p{L}\\p{N}\\p{M}]+"));
            auto add = [&shown](const QString &t) {
                shown += QString(t).replace(gaps, QStringLiteral(" ")).toCaseFolded() + QLatin1Char(' ');
            };
            for (const QString &id : d.pageIds()) {
                add(d.pageLabel(id));
                for (QWidget *w : d.pageWidget(id)->findChildren<QWidget *>()) {
                    add(w->toolTip());
                    if (auto *b = qobject_cast<QAbstractButton *>(w))
                        add(b->text());
                    else if (auto *s = qobject_cast<StaticText *>(w))
                        add(s->text());
                    else if (auto *wl = qobject_cast<WrapLabel *>(w))
                        add(wl->text());
                    else if (auto *ql = qobject_cast<QLabel *>(w))
                        add(ql->text());
                    else if (auto *g = qobject_cast<QGroupBox *>(w))
                        add(g->title());
                    else if (auto *c = qobject_cast<QComboBox *>(w))
                        for (int i = 0; i < c->count(); ++i)
                            add(c->itemText(i));
                }
                for (const QString &k : d.binder()->keysOf(d.pageWidget(id)))
                    if (const SettingDef *def = findSetting(k))
                        add(settingText(def->label));
            }
            for (const auto &s : table) {
                if (english.contains(s))
                    continue;
                for (const QString &to : s.second)
                    if (to.size() < 3 || !shown.contains(QLatin1Char(' ') + to))
                        errors << s.first + QStringLiteral(" -> ") + to;
            }
            if (!errors.isEmpty())
                all << l + QStringLiteral(" (not in the translated pages): ") + errors.join(QStringLiteral(", "));
        }
        translation::setLanguage(QStringLiteral("en"));
        coretext::clearCache();
        QVERIFY2(all.isEmpty(), qPrintable(all.join(QLatin1Char('\n'))));
    }
};

QTEST_MAIN(TstLang2)
#include "tst_lang2.moc"

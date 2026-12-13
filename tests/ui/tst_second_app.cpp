// SPDX-License-Identifier: GPL-3.0-or-later
// [mac-1] Two application objects one after the other (as tests/ui/tst_iss13.cpp makes them): the translation hub
// is a child of the first and dies with it. The second one starts as a program does: English with the English plural
// forms, no user's file, and a language can be set again. Before, the module kept a pointer to the freed hub: the
// second application had no plural forms ("2 file(s)") and currentLanguage() read freed memory (a crash on arm64
// macOS, ui_tst_iss13 initTestCase).
#include <optional>

#include <QtCore/QCoreApplication>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>

#include "ui/kit/fit_layout.h"
#include "ui/kit/translation.h"

using namespace mx::ui;

namespace {
QString files(int n)
{
    return QCoreApplication::translate("mx::ui::MainWindow", "%n file(s)", nullptr, n);
}

// what main() saw in and around the first application
struct First {
    QString plural, language, file;           // inside it, German from a user's file
    QString languageAfter, fileAfter;         // between the two
    int generationBefore = 0, generationAfter = 0;
} g_first;
} // namespace

class TstSecondApp : public QObject {
    Q_OBJECT
private slots:
    void firstApplication()
    {
        QCOMPARE(g_first.plural, QStringLiteral("2 Dateien"));
        QCOMPARE(g_first.language, QStringLiteral("de"));
        QCOMPARE(g_first.file, QStringLiteral(":/i18n/octomx_de.qm"));
        // gone with it: no language, no file, and code that keeps translated texts sees a change
        QCOMPARE(g_first.languageAfter, QStringLiteral("en"));
        QVERIFY(g_first.fileAfter.isEmpty());
        QVERIFY(g_first.generationAfter > g_first.generationBefore);
    }
    void secondStartsInEnglish()
    {
        QCOMPARE(translation::currentLanguage(), QStringLiteral("en"));
        QVERIFY(translation::current().isEmpty());
        QCOMPARE(files(1), QStringLiteral("1 file"));
        QCOMPARE(files(2), QStringLiteral("2 files"));   // the English plural forms are installed again
        QVERIFY(!fit::autoFit());
    }
    void secondTakesALanguage()
    {
        QVERIFY(translation::setLanguage(QStringLiteral("de")));
        QCOMPARE(translation::currentLanguage(), QStringLiteral("de"));
        QCOMPARE(files(2), QStringLiteral("2 Dateien"));
        QCOMPARE(translation::sourceOf(QStringLiteral("%n Dateien")), QStringLiteral("%n file(s)"));   // kept before %n is filled
        QVERIFY(fit::autoFit());
        QVERIFY(translation::apply(QStringLiteral(":/i18n/octomx_de.qm")));
        QCOMPARE(translation::current(), QStringLiteral(":/i18n/octomx_de.qm"));
        QVERIFY(translation::apply(QString()));
        QVERIFY(translation::setLanguage(QStringLiteral("en")));
        QCOMPARE(files(2), QStringLiteral("2 files"));
        QVERIFY(!fit::autoFit());
    }
};

int main(int argc, char **argv)
{
    std::optional<QApplication> app;
    app.emplace(argc, argv);
    translation::setLanguage(QStringLiteral("en"));
    translation::apply(QStringLiteral(":/i18n/octomx_de.qm"));   // a user's file (German): its language shows
    g_first.plural = files(2);
    g_first.language = translation::currentLanguage();
    g_first.file = translation::current();
    g_first.generationBefore = translation::generation();
    app.reset();
    g_first.languageAfter = translation::currentLanguage();
    g_first.fileAfter = translation::current();
    g_first.generationAfter = translation::generation();
    app.emplace(argc, argv);
    int rc = 0;
    {
        TstSecondApp t;
        rc = QTest::qExec(&t, argc, argv);
    }
    app.reset();
    return rc;
}

#include "tst_second_app.moc"

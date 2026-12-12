// SPDX-License-Identifier: GPL-3.0-or-later
// [crash-1] The problem report: no personal data in it, and the window around it.
#include <QtTest/QtTest>

#include <QtGui/QClipboard>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPlainTextEdit>

#include "mock/mock_core.h"
#include "mx/net_policy.h"
#include "mx/problem_report.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/problem_report_dialog.h"
#include "ui/main_window.h"

using mx::report::Scrubber;

class TstProblemReport : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void keepsOwnText();
    void replaced_data();
    void replaced();
    void everyShapeOfALine();
    void sameTextSameNumber();
    void crashFileLines();
    void settings();
    void window();
    void helpMenu();

private:
    QTemporaryDir m_dir;
    std::unique_ptr<mx::Core> m_core;
};

void TstProblemReport::initTestCase()
{
    m_core.reset(mx::createMockCore(m_dir.path()));
    m_core->start();
}

void TstProblemReport::keepsOwnText()
{
    Scrubber s;
    for (const QString l : {"2026-11-25 12:59:37.610 I mx.gnutella: TLS on 4 of 4 ultrapeer links (encryption preferred)",
                            "2026-11-25 12:59:36.187 I mx.net: init plugin \"BitTorrent\"",
                            "2026-11-25 12:59:36.187 W mx.core: Verify File: cannot read",
                            "2026-11-25 12:59:36.187 I mx.net: init plugin \"Soulseek\"",   // [slsk-1]
                            "2026-11-25 12:59:37.187 I mx.net: Soulseek: logged in, listening on port 2234",
                            "2026-11-25 12:59:38.187 I mx.net: Soulseek: logged out: the same name logged in somewhere else",
                            "2026-11-25 12:59:36.227 I mx.bt: restored 0 torrents from disk"})
        QCOMPARE(s.line(l), l);
}

// private = what must not survive, not even in part (words of 3 letters and more)
void TstProblemReport::replaced_data()
{
    QTest::addColumn<QString>("line");
    QTest::addColumn<QString>("hidden");
    QTest::newRow("file name") << "d12 complete, moved to %1" << "Big Buck Bunny 1080p.mkv";
    QTest::newRow("file name, words of the log") << "restart d12 %1 : disposing of" << "Bunny the file of the Forest.avi";
    QTest::newRow("quoted") << "library: hashing \"%1\" failed" << "download complete.iso";
    QTest::newRow("quoted, quotes inside") << "added \"%1\" 3" << "My \\\"Best\\\" download.iso";
    QTest::newRow("posix path") << "cannot open %1 Permission denied" << "/home/demo/quentin/Musik/Ordner/liste.txt";
    QTest::newRow("posix path with blanks") << "cannot open %1" << "/home/demo/quentin/Meine Dateien/eine liste.txt";
    QTest::newRow("home") << "opened %1 schema version 1" << "~/Documents/quentin.db";
    QTest::newRow("windows path") << "cannot open %1: error" << "C:\\Users\\Quentin\\Downloads\\liste.txt";
    QTest::newRow("windows path, slashes") << "cannot open %1: error" << "D:/Users/Quentin/liste.txt";
    QTest::newRow("unc") << "cannot open %1" << "\\\\nas-quentin\\musik\\liste.txt";
    QTest::newRow("file url") << "opened %1" << "file:///home/demo/quentin/liste.txt";
    QTest::newRow("ipv4") << "connected to ultrapeer %1 in 460 ms" << "192.0.2.17:6346";
    QTest::newRow("ipv4 no port") << "external address %1 (reported)" << "198.51.100.201";
    QTest::newRow("ipv6") << "connected to %1" << "2001:db8:85a3::8a2e:370:7334";
    QTest::newRow("ipv6 port") << "connected to [%1]:4662" << "2001:db8:85a3::8a2e:370:7334";
    QTest::newRow("ipv6 short") << "connected to %1" << "2001:db8::1";
    QTest::newRow("mac") << "adapter %1" << "a4:5e:60:c1:9f:02";
    QTest::newRow("host") << "connected to %1" << "peer17.dyn.example.net:4662";
    QTest::newRow("url") << "update check: %1 failed" << "https://quentin:pass@example.org/a?token=abcdef";
    QTest::newRow("magnet") << "added %1" << "magnet:?xt=urn:btih:dd8255ecdc7ca55fb0bbf81323d87062db1f6d1c&dn=Big+Buck+Bunny";
    QTest::newRow("ed2k") << "added %1" << "ed2k://|file|Big Buck Bunny.avi|12345678|31D6CFE0D16AE931B73C59D7E0C089C0|/";
    QTest::newRow("hash") << "seeding %1" << "dd8255ecdc7ca55fb0bbf81323d87062db1f6d1c";
    QTest::newRow("base32") << "share %1" << "3WBFL3G4PSSV7MF37AJSHWDQMLNR63I4";
    QTest::newRow("mail") << "from %1" << "quentin.b@example.org";
    QTest::newRow("user") << "chat: %1 connected" << "Quentin_77";
    QTest::newRow("long number") << "bytes %1 sent" << "276134947";
    QTest::newRow("number with commas") << "bytes %1 sent" << "276,134,947";
    QTest::newRow("other letters") << "added %1" << QString::fromUtf8("Фильм про кролика");
    QTest::newRow("chinese") << "added %1 to the list" << QString::fromUtf8("大雄兔電影");
    QTest::newRow("accents") << "added %1" << QString::fromUtf8("Élodie Brûlée");
}

static QStringList wordsOf(const QString &s)
{
    static const QRegularExpression split("[^\\w]+", QRegularExpression::UseUnicodePropertiesOption);
    QStringList l;
    for (const QString &w : s.split(split, Qt::SkipEmptyParts))
        if (w.size() >= 3 || w.at(0).unicode() > 0x2E00) l << w;
    return l;
}

void TstProblemReport::replaced()
{
    QFETCH(QString, line);
    QFETCH(QString, hidden);
    const QString frame = QString(line).remove("%1");
    for (const QString &prefix : {QString(), QString("2026-11-25 12:59:37.610 I mx.core: ")}) {
        const QString out = Scrubber().line(prefix + line.arg(hidden));
        for (const QString &w : wordsOf(hidden))
            if (!frame.contains(w)) QVERIFY2(!out.contains(w, Qt::CaseInsensitive), qPrintable(out + "\n  still has: " + w));
        QVERIFY2(out.contains('<'), qPrintable(out));
    }
}

// each kind of personal data in each shape of a log line; known names (a search, a file in the lists)
// also when they consist only of words of the log
void TstProblemReport::everyShapeOfALine()
{
    const QStringList shapes = {"%1", "\"%1\"", "'%1'", "(%1)", "[%1]", "%1: failed", "search: %1", "name=%1", "for %1, 3 sources", "download %1 removed from the list",
                                "<%1>", "file %1 %1", "%1 connected, 12 peers"};
    const QStringList privates = {"Big Buck Bunny", "bunny.mkv", "Quentin77", "192.0.2.99", "192.0.2.99:80", "2001:db8::77", "/srv/quentin/bunny",
                                 "C:\\quentin\\bunny.txt", "http://example.org/quentin", "quentin@example.org",
                                 "31D6CFE0D16AE931B73C59D7E0C089C0"};
    for (const QString &shape : shapes) {
        for (const QString &hidden : privates) {
            QString l = shape;
            l.replace("%1", hidden);
            const QString out = Scrubber().message(l);
            for (const QString &w : wordsOf(hidden)) QVERIFY2(!out.contains(w, Qt::CaseInsensitive), qPrintable(l + "\n  -> " + out));
        }
        for (const QString &known : {QString("free download"), QString("the complete file")}) {
            QString l = shape;
            l.replace("%1", known.toUpper());
            const QString out = Scrubber({known}).message(l);
            QVERIFY2(!out.contains(known, Qt::CaseInsensitive), qPrintable(l + "\n  -> " + out));
        }
    }
}

void TstProblemReport::sameTextSameNumber()
{
    Scrubber s;
    const QString a = s.message("connected to 192.0.2.1:80"), b = s.message("connected to 192.0.2.2:80"), c = s.message("connected to 192.0.2.1:80");
    QCOMPARE(a, QString("connected to <address 1>"));
    QCOMPARE(b, QString("connected to <address 2>"));
    QCOMPARE(c, a);
}

void TstProblemReport::crashFileLines()
{
    const QString good = "OctoMX crash file 1\nversion: 5.10.0\nbuild: linux-x86_64 0123abcd\nsystem: Ubuntu 24.04.1 LTS, linux 6.17.0-41-generic, x86_64\n"
                         "qt: 6.12.1\ntime: 2026-12-04 13:22:11 UTC (1796390531)\nuptime: 12 s\nreason: SIGSEGV (invalid memory access), address 0x10\n"
                         "exception type: St13runtime_error\nthread: other libtorrent-net\nstack:\n 0  octomx +0x1a2b\n 1  libQt6Core.so.6 +0x22\n 2  unknown\n 3~ libc.so.6 +0x1\nend\n";
    QCOMPARE(mx::report::crashText(good), good);
    QCOMPARE(mx::report::crashText(good + "/home/demo/quentin/liste.txt\n 4  /home/demo/quentin +0x1\nthread: quentin\n"), good);
}

void TstProblemReport::settings()
{
    mx::Settings *s = m_core->settings();
    s->setValue(mx::keys::api::Token, "hidden-token-123");
    s->setValue(mx::keys::connection::ProxyPassword, "hunter2hunter2");
    s->setValue(mx::keys::identity::ScreenName, "PrivateName77");
    s->setValue(mx::keys::soulseek::UserName, "quentin_slsk");   // [slsk-1]
    s->setValue(mx::keys::soulseek::Password, "hunter2slsk");
    s->setValue(mx::keys::soulseek::Confirmed, "0123456789abcdef");
    s->setValue(mx::keys::soulseek::Server, "server.quentin.example.org:2242");
    for (const char *known : {"quentin_slsk", "hunter2slsk"}) QVERIFY(mx::report::knownNames(m_core.get()).contains(QString::fromLatin1(known)));
    s->setValue(mx::keys::transfers::IncomingDir, "/home/demo/quentin/in");
    s->setValue(mx::keys::bt::ListenPort, 45678);
    s->setValue(mx::keys::bt::ExtraTrackers, QStringList{"http://tracker.example.org/quentin"});
    s->setValue(mx::keys::transfers::MaxDownloads, 7);
    const QString t = mx::report::settingsText(s);
    for (const char *no : {"hidden-token", "hunter2", "PrivateName77", "quentin", "45678", "example.org", "0123456789abcdef", "soulseek/userName", "api/token", "assword", "screenName", "incomingDir"})
        QVERIFY2(!t.contains(no), qPrintable(t));
    QVERIFY2(t.contains("transfers/maxDownloads = 7\n"), qPrintable(t));
    QVERIFY2(t.contains("bt/listenPort (changed)\n") && t.contains("bt/extraTrackers (changed)\n"), qPrintable(t));
}

void TstProblemReport::window()
{
    using mx::ui::ProblemReportDialog;
    QVERIFY(QDir(m_dir.path()).mkpath("logs"));
    QFile log(m_dir.filePath("logs/octomx.log"));
    QVERIFY(log.open(QIODevice::WriteOnly | QIODevice::Append));
    log.write("2026-11-25 12:59:37.610 I mx.net: connected to 192.0.2.5:4662 as PrivateName77\n"
              "2026-11-25 13:59:37.610 I mx.net: disconnecting\n");
    log.close();

    ProblemReportDialog d(m_core.get(), true, QDateTime::fromString("2026-11-25T13:30:00", Qt::ISODate));
    d.show();
    auto *text = d.findChild<QPlainTextEdit *>("reportText");
    auto *tick = d.findChild<QCheckBox *>("reportLog");
    QVERIFY(text && tick && !text->isReadOnly() && !tick->isChecked());
    for (QWidget *w : d.findChildren<QWidget *>())
        if (qobject_cast<QAbstractButton *>(w)) QVERIFY2(!w->toolTip().isEmpty(), qPrintable(w->objectName()));
    QVERIFY(!d.reportText().contains("disconnecting") && !d.reportText().contains("connected to"));
    QVERIFY(d.reportText().contains("left no crash file"));
    // [iss-11] G-2 the test setting in the environment is in the report (ctest sets it)
    QCOMPARE(d.reportText().contains("restricted to this computer by MX_LOOPBACK_ONLY=1"), mx::netpolicy::loopbackOnly());

    text->insertPlainText("my own words");
    const QString before = d.reportText();
    tick->click();
    QVERIFY2(d.reportText().startsWith(before), qPrintable(d.reportText()));
    QVERIFY2(d.reportText().contains("mx.net: connected to <address "), qPrintable(d.reportText()));
    QVERIFY(!d.reportText().contains("192.0.2.5") && !d.reportText().contains("PrivateName77"));
    QVERIFY(!d.reportText().contains("disconnecting"));   // written after the start: not about the last session
    tick->click();
    QCOMPARE(d.reportText(), before);

    d.findChild<QAbstractButton *>("reportCopy")->click();
    QCOMPARE(QGuiApplication::clipboard()->text(), before);
    const QString file = m_dir.filePath("report.txt");
    ProblemReportDialog::s_saveHook = [file](QWidget *, const QString &) { return file; };
    d.findChild<QAbstractButton *>("reportSave")->click();
    QFile saved(file);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(saved.readAll()), before);
    QString url;
    ProblemReportDialog::s_openUrlHook = [&url](const QString &u) { url = u; };
    d.findChild<QAbstractButton *>("reportGitHub")->click();
    const QUrl u(url);
    QCOMPARE(u.host(), QString("github.com"));
    QCOMPARE(u.path(), QString("/robtacconelli/OctoMX/issues/new"));
    QVERIFY2(url.size() < 400 && !url.contains("words"), qPrintable(url));   // the report is not in it
    ProblemReportDialog::s_saveHook = nullptr;
    ProblemReportDialog::s_openUrlHook = nullptr;
}

void TstProblemReport::helpMenu()
{
    mx::ui::MainWindow mw(m_core.get());
    auto *a = mw.findChild<QAction *>("helpProblemReport");
    if (!a) {
        mw.helpMenu();
        a = mw.findChild<QAction *>("helpProblemReport");
    }
    QVERIFY(a && !a->toolTip().isEmpty());
    a->trigger();
    auto *d = mw.findChild<mx::ui::ProblemReportDialog *>();
    QVERIFY(d && d->isVisible());
    QVERIFY(!d->reportText().contains("Last stop"));
    d->close();
}

QTEST_MAIN(TstProblemReport)
#include "tst_problem_report.moc"

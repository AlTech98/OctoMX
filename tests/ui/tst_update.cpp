// SPDX-License-Identifier: GPL-3.0-or-later
// [post-1] Check for Updates against a local fake server (never GitHub): newer / same / older /
// pre-release / draft / malformed / 404 / rate limited (403 + 429) / timeout / unreachable; the
// request headers (Accept, User-Agent, nothing else of ours); the version compare and the release
// note excerpt; the UI: Help menu, About button, the offer box with its three answers, Skip This
// Version remembered, "You have the latest version", quiet automatic check at most once a day,
// and no request at all when the policy forbids it.
// [upd-1] the self-update in the UI, against the same kind of local server with a throwaway key
// and a fake installed package: auto mode (quiet download, Ready box, Restart Now installs at exit
// and starts the new program), ask mode (Update Now, Later installs at exit, one balloon), notify
// mode, a tampered archive, an unsigned release, a folder that cannot be written, a downgrade,
// Skip This Version in the Ready box, the migration of updates/checkAtStart, the Settings radios
// (with tool tips), the About box line and the real boxes.
// [pkg-1] every release here also has the .deb as one more asset and one more SHA256SUMS line (as the
// real releases since 6.00), which the self-update ignores; a copy installed by a system package
// (system-package.txt) only tells, in every mode and in Help > Check for Updates..., downloads nothing,
// and its Settings show the self-update choices disabled with the reason.
#include <QtCore/QDateTime>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QTimeZone>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QtTest>

#include <memory>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QMessageBox>

#include "uib_helpers.h"
#include "upd1_support.h"
#include "mx/update_install.h"
#include "ui/dialogs/settings_dialog.h"
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QRadioButton>
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "mx/update_check.h"
#include "ui/dialogs/about_dialog.h"
#include "ui/kit/widgets.h"
#include "ui/update_ui.h"
#include "ui/restart.h"
#include "ui/os_integration.h"
#include "ui/tray.h"

Q_DECLARE_METATYPE(mx::UpdateChecker::Result)

using namespace mx;
using namespace mx::ui;

namespace {

// a tiny HTTP/1.1 server on 127.0.0.1: answers by path, records the request heads
class FakeServer : public QObject {
public:
    QTcpServer server;
    QList<QByteArray> requests;
    QHash<QString, QPair<int, QByteArray>> routes;   // path -> (status, body)
    QHash<QString, QByteArray> extraHeaders;         // path -> raw header lines
    QStringList silent;                              // paths that never answer (timeout)

    FakeServer()
    {
        server.listen(QHostAddress::LocalHost, 0);
        connect(&server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = server.nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, s, [this, s] {
                    QByteArray &buf = m_buf[s];
                    buf += s->readAll();
                    if (!buf.contains("\r\n\r\n"))
                        return;
                    requests << buf;
                    const QString path = QString::fromLatin1(buf.split(' ').value(1));
                    buf.clear();
                    if (silent.contains(path))
                        return;
                    const auto r = routes.value(path, qMakePair(404, QByteArray("{\"message\":\"Not Found\"}")));
                    QByteArray out = "HTTP/1.1 " + QByteArray::number(r.first) + " X\r\nContent-Type: application/json\r\n";
                    out += extraHeaders.value(path);
                    out += "Content-Length: " + QByteArray::number(r.second.size()) + "\r\nConnection: close\r\n\r\n" + r.second;
                    s->write(out);
                    s->disconnectFromHost();
                });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
    }
    QString url(const QString &path) const { return QStringLiteral("http://127.0.0.1:%1%2").arg(server.serverPort()).arg(path); }

private:
    QHash<QTcpSocket *, QByteArray> m_buf;
};

QByteArray release(const char *tag, bool pre = false, bool draft = false, const char *body = "## What's new\n\n* A light theme\n* Check for updates")
{
    QJsonObject o;
    o.insert(QStringLiteral("tag_name"), QString::fromLatin1(tag));
    o.insert(QStringLiteral("name"), QStringLiteral("OctoMX ") + QString::fromLatin1(tag));
    o.insert(QStringLiteral("body"), QString::fromLatin1(body));
    o.insert(QStringLiteral("html_url"), QStringLiteral("https://github.com/robtacconelli/OctoMX/releases/tag/") + QString::fromLatin1(tag));
    o.insert(QStringLiteral("draft"), draft);
    o.insert(QStringLiteral("prerelease"), pre);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

// "4.1.0" -> "v4.2.0" etc.
QByteArray bumped(int dMinor)
{
    QList<int> v = parseVersion(QStringLiteral(MX_VERSION_FULL));
    while (v.size() < 3)
        v << 0;
    v[1] += dMinor;
    if (v[1] < 0) {
        v[1] = 0;
        v[0] -= 1;
    }
    return "v" + QByteArray::number(v[0]) + "." + QByteArray::number(v[1]) + ".0";
}

} // namespace

class TstUpdate : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    FakeServer *m_srv = nullptr;

    UpdateChecker::Result runCheck(const QString &path, int timeoutMs = 5000)
    {
        SimpleSettings s;
        s.setValue(QString(keys::updates::Url), m_srv->url(path));
        UpdateChecker c(&s, QStringLiteral(MX_VERSION_FULL));
        c.setTimeoutMs(timeoutMs);
        QSignalSpy spy(&c, &UpdateChecker::finished);
        c.check();
        if (!spy.wait(timeoutMs + 5000))
            return {};
        return spy.first().first().value<UpdateChecker::Result>();
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        qRegisterMetaType<UpdateChecker::Result>();
        m_srv = new FakeServer;
        QVERIFY(m_srv->server.isListening());
        m_srv->routes.insert(QStringLiteral("/newer"), {200, release(bumped(1).constData())});
        m_srv->routes.insert(QStringLiteral("/same"), {200, release((QByteArray("v") + MX_VERSION_FULL).constData())});
        m_srv->routes.insert(QStringLiteral("/older"), {200, release(bumped(-1).constData())});
        m_srv->routes.insert(QStringLiteral("/pre"), {200, release(bumped(1).constData(), true)});
        m_srv->routes.insert(QStringLiteral("/pretag"), {200, release((bumped(1) + "-beta1").constData())});
        m_srv->routes.insert(QStringLiteral("/draft"), {200, release(bumped(1).constData(), false, true)});
        m_srv->routes.insert(QStringLiteral("/bad"), {200, QByteArray("{\"tag_name\": ")});
        m_srv->routes.insert(QStringLiteral("/notag"), {200, QByteArray("{\"name\":\"x\"}")});
        m_srv->routes.insert(QStringLiteral("/rl403"), {403, QByteArray("{\"message\":\"API rate limit exceeded\"}")});
        m_srv->extraHeaders.insert(QStringLiteral("/rl403"), "X-RateLimit-Remaining: 0\r\n");
        m_srv->routes.insert(QStringLiteral("/rl429"), {429, QByteArray("{}")});
        m_srv->routes.insert(QStringLiteral("/html"), {200, release(bumped(1).constData(), false, false,
                                                                    "<b>bold</b> [link](https://example.org/x) **strong**\n- one\n- two")});
        m_srv->silent << QStringLiteral("/slow");
        // nothing in this test may leave the machine
        QVERIFY(!qEnvironmentVariableIsSet("MX_UPDATE_REAL"));
    }

    void versions()
    {
        QCOMPARE(parseVersion(QStringLiteral("v4.2")), QList<int>({4, 2}));
        QCOMPARE(parseVersion(QStringLiteral("4.2.1")), QList<int>({4, 2, 1}));
        QCOMPARE(parseVersion(QStringLiteral("V10.0.3")), QList<int>({10, 0, 3}));
        QVERIFY(parseVersion(QStringLiteral("v4.2.0-rc1")).isEmpty());
        QVERIFY(parseVersion(QStringLiteral("latest")).isEmpty());
        QCOMPARE(compareVersions(QStringLiteral("4.1"), QStringLiteral("4.1.0")), 0);
        QCOMPARE(compareVersions(QStringLiteral("4.10"), QStringLiteral("4.9.9")), 1);   // numeric, not text
        QCOMPARE(compareVersions(QStringLiteral("v4.1.1"), QStringLiteral("4.1")), 1);
        QCOMPARE(compareVersions(QStringLiteral("3.99"), QStringLiteral("4.0")), -1);
        QCOMPARE(displayVersion(QStringLiteral("4.2.0")), QStringLiteral("4.2"));
        QCOMPARE(displayVersion(QStringLiteral("4.2.1")), QStringLiteral("4.2.1"));
        QCOMPARE(displayVersion(QStringLiteral("5")), QStringLiteral("5.0"));
        // [ver-1] from 6 on the minor has two digits; 5.x keeps its names; numbers compare as numbers
        QCOMPARE(displayVersion(QStringLiteral("5.15.0")), QStringLiteral("5.15"));
        QCOMPARE(displayVersion(QStringLiteral("5.9.0")), QStringLiteral("5.9"));
        QCOMPARE(displayVersion(QStringLiteral("v6.0.0")), QStringLiteral("6.00"));
        QCOMPARE(displayVersion(QStringLiteral("6.0")), QStringLiteral("6.00"));
        QCOMPARE(displayVersion(QStringLiteral("6.00")), QStringLiteral("6.00"));
        QCOMPARE(displayVersion(QStringLiteral("6.0.1")), QStringLiteral("6.00.1"));
        QCOMPARE(displayVersion(QStringLiteral("6.1.0")), QStringLiteral("6.01"));
        QCOMPARE(displayVersion(QStringLiteral("6.12.0")), QStringLiteral("6.12"));
        QCOMPARE(displayVersion(QStringLiteral("7")), QStringLiteral("7.00"));
        QCOMPARE(compareVersions(QStringLiteral("6.00"), QStringLiteral("5.15")), 1);
        QCOMPARE(compareVersions(QStringLiteral("6.01"), QStringLiteral("6.10")), -1);
        QCOMPARE(compareVersions(QStringLiteral("6.0"), QStringLiteral("6.00")), 0);   // one version: a skip of "6.0" is a skip of "6.00"
        QCOMPARE(compareVersions(QStringLiteral("6.00.1"), QStringLiteral("6.0.1")), 0);
        QCOMPARE(compareVersions(QStringLiteral("v6.0.0"), QStringLiteral("5.15")), 1);
        // [pkg-604] 6.10 follows 6.02 (nothing between them): a 6.02 copy sees the tag v6.10.0 as newer
        QCOMPARE(displayVersion(QStringLiteral("v6.10.0")), QStringLiteral("6.10"));
        QCOMPARE(compareVersions(QStringLiteral("v6.10.0"), QStringLiteral("6.02")), 1);
        QCOMPARE(compareVersions(QStringLiteral("6.02"), QStringLiteral("6.10")), -1);
        QCOMPARE(compareVersions(QStringLiteral("6.10"), QStringLiteral("6.10.0")), 0);
        // the build's own shown version (CMake) is the same text as displayVersion() of its full version
        QCOMPARE(displayVersion(QStringLiteral(MX_VERSION_FULL)).section(QLatin1Char('.'), 0, 1), QStringLiteral(MX_VERSION_STRING));
        QVERIFY(isPrereleaseTag(QStringLiteral("v4.2.0-beta1")));
        QVERIFY(isPrereleaseTag(QStringLiteral("4.2rc1")));
        QVERIFY(!isPrereleaseTag(QStringLiteral("v4.2.0")));
        // the excerpt is plain text: no HTML, no Markdown markers, links reduced to their text
        const QString ex = releaseNotesExcerpt(QStringLiteral("## Hello\n\n<b>bold</b> [link](https://example.org/x) **strong** `code`\n- one\n* two\n```\nhidden\n```\n"));
        QCOMPARE(ex, QStringLiteral("Hello\nbold link strong code\n* one\n* two"));
        const QString longNotes = QString(QStringLiteral("line\n\n")).repeated(30);   // 30 paragraphs
        QCOMPARE(releaseNotesExcerpt(longNotes, 3).count(QLatin1Char('\n')), 2);
        // [small-612] the notes file breaks its paragraphs and list items over lines: one line each in the window, as
        // GitHub shows them (lazy continuation lines too); headings, tables, code and a hard break (two spaces or a
        // backslash at the end) keep their lines; "Title\n===" is a heading
        const QString wrapped = QStringLiteral(
            "## OctoMX 9.1\n\nThe first sentence goes on\nover a second line and\na third.\n\n- an item that\n  runs on\n"
            "- the next item\nthat runs on lazily\n1. a numbered\n   item\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n"
            "Last words  \nafter a hard break\\\nand another.\n\nA title\n===\nUnder it\nit goes on.\n\n```\nhidden\ncode\n```\n"
            "    indented code\n    stays\n");
        QCOMPARE(releaseNotesExcerpt(wrapped, 40, 2000),
                 QStringLiteral("OctoMX 9.1\nThe first sentence goes on over a second line and a third.\n* an item that runs on\n"
                                "* the next item that runs on lazily\n* a numbered item\n| a | b |\n|---|---|\n| 1 | 2 |\n"
                                "Last words\nafter a hard break\nand another.\nA title\nUnder it it goes on.\nindented code\nstays"));
        // the limits count the joined lines
        QCOMPARE(releaseNotesExcerpt(wrapped, 2, 2000), QStringLiteral("OctoMX 9.1\nThe first sentence goes on over a second line and a third. ..."));
        QVERIFY(releaseNotesExcerpt(QString(900, QLatin1Char('x')), 8, 100).size() <= 104);
        ReleaseInfo r;
        r.htmlUrl = QStringLiteral("https://evil.example.org/x");
        QCOMPARE(releasePageUrl(r), QString::fromLatin1(kReleasesPage));   // only github.com pages are opened
        r.htmlUrl = QStringLiteral("https://github.com/robtacconelli/OctoMX/releases/tag/v9.0.0");
        QCOMPARE(releasePageUrl(r), r.htmlUrl);
    }

    void outcomes()
    {
        UpdateChecker::Result r = runCheck(QStringLiteral("/newer"));
        QCOMPARE(int(r.outcome), int(UpdateChecker::Outcome::Newer));
        QCOMPARE(r.release.tag, QString::fromLatin1(bumped(1)));
        QCOMPARE(int(runCheck(QStringLiteral("/same")).outcome), int(UpdateChecker::Outcome::UpToDate));
        QCOMPARE(int(runCheck(QStringLiteral("/older")).outcome), int(UpdateChecker::Outcome::Older));
        QCOMPARE(int(runCheck(QStringLiteral("/pre")).outcome), int(UpdateChecker::Outcome::NotOffered));
        QCOMPARE(int(runCheck(QStringLiteral("/pretag")).outcome), int(UpdateChecker::Outcome::NotOffered));
        QCOMPARE(int(runCheck(QStringLiteral("/draft")).outcome), int(UpdateChecker::Outcome::NotOffered));
        r = runCheck(QStringLiteral("/bad"));
        QCOMPARE(int(r.outcome), int(UpdateChecker::Outcome::Failed));
        QVERIFY(r.error.contains(QStringLiteral("does not understand")));
        QCOMPARE(int(runCheck(QStringLiteral("/notag")).outcome), int(UpdateChecker::Outcome::Failed));
        r = runCheck(QStringLiteral("/missing"));
        QCOMPARE(r.httpStatus, 404);
        QVERIFY(r.error.contains(QStringLiteral("No published release")));
        r = runCheck(QStringLiteral("/rl403"));
        QVERIFY(r.rateLimited);
        QCOMPARE(int(r.outcome), int(UpdateChecker::Outcome::Failed));
        r = runCheck(QStringLiteral("/rl429"));
        QVERIFY(r.rateLimited);
        r = runCheck(QStringLiteral("/slow"), 400);
        QVERIFY(r.timedOut);
        QCOMPARE(int(r.outcome), int(UpdateChecker::Outcome::Failed));
        // unreachable: a port nobody listens on
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        const quint16 dead = probe.serverPort();
        probe.close();
        SimpleSettings s;
        s.setValue(QString(keys::updates::Url), QStringLiteral("http://127.0.0.1:%1/latest").arg(dead));
        UpdateChecker c(&s, QStringLiteral(MX_VERSION_FULL));
        c.setTimeoutMs(4000);   // Windows retries a refused connect for a few seconds
        QSignalSpy spy(&c, &UpdateChecker::finished);
        c.check();
        QVERIFY(spy.wait(12000));
        r = spy.first().first().value<UpdateChecker::Result>();
        QCOMPARE(int(r.outcome), int(UpdateChecker::Outcome::Failed));
        QVERIFY2(r.error.contains(QStringLiteral("could not be reached")) || r.timedOut, qPrintable(r.error));
    }

    void requestHeaders()
    {
        m_srv->requests.clear();
        runCheck(QStringLiteral("/same"));
        QCOMPARE(m_srv->requests.size(), 1);
        const QByteArray head = m_srv->requests.first().toLower();
        QVERIFY(head.startsWith("get /same http/1.1"));
        QVERIFY(head.contains("accept: application/vnd.github+json"));
        QVERIFY(head.contains(QByteArray("user-agent: octomx/") + QByteArray(MX_VERSION_FULL)));
        QVERIFY(!head.contains("cookie"));
        QVERIFY(!head.contains("authorization"));
        // the schema default points at GitHub's releases/latest of the project
        QCOMPARE(settingDefault(keys::updates::Url).toString(),
                 QStringLiteral("https://api.github.com/repos/robtacconelli/OctoMX/releases/latest"));
        QVERIFY(findSetting(keys::updates::Url)->hidden);
        QCOMPARE(settingDefault(keys::updates::CheckAtStart).toBool(), true);
    }

    void manualCheckUi()
    {
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p1")));
        MainWindow *mw = app.mw;
        UpdateController *uc = UpdateController::of(mw);
        QVERIFY(uc);
        Settings *s = app.core->settings();
        // tests: the default policy only allows a check when the address was set on purpose
        QCOMPARE(int(UpdateController::policy()), int(UpdateController::Policy::IfUrlSet));
        QStringList messages;
        UpdateController::s_messageHook = [&](const QString &t) { messages << t; };
        m_srv->requests.clear();
        mw->checkForUpdates();
        QCOMPARE(messages.size(), 1);
        QVERIFY(messages.last().contains(QStringLiteral("off in this test run")));
        QCOMPARE(m_srv->requests.size(), 0);   // nothing was asked

        // the Help button's menu: About OctoMX... (default) / Check for Updates... / Problem Report... / Terms of Use...
        QMenu *hm = mw->helpMenu();
        QCOMPARE(hm->actions().size(), 4);
        QCOMPARE(hm->actions().at(2)->text(), QStringLiteral("Problem Report..."));   // [crash-1]
        QCOMPARE(hm->actions().at(3)->text(), QStringLiteral("Terms of Use..."));
        QCOMPARE(hm->actions().at(0)->text(), QStringLiteral("About OctoMX..."));
        QCOMPARE(hm->actions().at(1)->text(), QStringLiteral("Check for Updates..."));
        QCOMPARE(hm->defaultAction(), hm->actions().at(0));

        // a newer version: the offer box text and the three answers
        s->setValue(QString(keys::updates::Url), m_srv->url(QStringLiteral("/newer")));
        QList<UpdateController::Offer> offers;
        int answer = UpdateController::RemindLater;
        UpdateController::s_offerHook = [&](const UpdateController::Offer &o) {
            offers << o;
            return answer;
        };
        QStringList opened;
        UpdateController::s_openUrlHook = [&](const QString &u) { opened << u; };
        QSignalSpy done(uc, &UpdateController::checkFinished);
        hm->actions().at(1)->trigger();   // Help ▸ Check for Updates...
        QVERIFY(done.wait(5000));
        QCOMPARE(offers.size(), 1);
        const QString want = QStringLiteral("OctoMX %1 is available (you have %2).")
                                 .arg(displayVersion(QString::fromLatin1(bumped(1))), displayVersion(QStringLiteral(MX_VERSION_FULL)));
        QVERIFY2(offers.last().text.startsWith(want), qPrintable(offers.last().text));
        QVERIFY(offers.last().text.contains(QStringLiteral("* A light theme")));
        QVERIFY(!offers.last().text.contains(QChar(0x2014)));
        QCOMPARE(opened.size(), 0);   // Remind Me Later: nothing
        QVERIFY(s->s(keys::updates::SkipVersion).isEmpty());
        answer = UpdateController::OpenPage;
        mw->checkForUpdates();
        QVERIFY(done.wait(5000));
        QCOMPARE(opened, QStringList({QStringLiteral("https://github.com/robtacconelli/OctoMX/releases/tag/") + QString::fromLatin1(bumped(1))}));
        answer = UpdateController::SkipVersion;
        mw->checkForUpdates();
        QVERIFY(done.wait(5000));
        QCOMPARE(s->s(keys::updates::SkipVersion), QString::fromLatin1(bumped(1)).mid(1));
        // a manual check still shows a skipped version (the user asked)
        const int before = int(offers.size());
        answer = UpdateController::RemindLater;
        mw->checkForUpdates();
        QVERIFY(done.wait(5000));
        QCOMPARE(int(offers.size()), before + 1);
        // HTML in the release notes stays plain text
        s->setValue(QString(keys::updates::Url), m_srv->url(QStringLiteral("/html")));
        mw->checkForUpdates();
        QVERIFY(done.wait(5000));
        QVERIFY(offers.last().notes.contains(QStringLiteral("bold link strong")));
        QVERIFY(!offers.last().notes.contains(QLatin1Char('<')));

        // same / older / pre-release: "You have the latest version"; failures: a plain message
        messages.clear();
        for (const char *p : {"/same", "/older", "/pre"}) {
            s->setValue(QString(keys::updates::Url), m_srv->url(QString::fromLatin1(p)));
            mw->checkForUpdates();
            QVERIFY(done.wait(5000));
        }
        QCOMPARE(messages.size(), 3);
        for (const QString &m : std::as_const(messages))
            QVERIFY2(m.startsWith(QStringLiteral("You have the latest version (OctoMX %1)").arg(displayVersion(QStringLiteral(MX_VERSION_FULL)))),
                     qPrintable(m));
        messages.clear();
        for (const char *p : {"/bad", "/missing", "/rl429"}) {
            s->setValue(QString(keys::updates::Url), m_srv->url(QString::fromLatin1(p)));
            mw->checkForUpdates();
            QVERIFY(done.wait(5000));
        }
        QCOMPARE(messages.size(), 3);
        QVERIFY(messages.at(0).startsWith(QStringLiteral("OctoMX could not check for updates.")));
        QVERIFY(messages.at(2).contains(QStringLiteral("try again later")));

        // the About box has the button too
        {
            AboutDialog about(app.core);   // on the stack: no parent
            QSignalSpy req(&about, &AboutDialog::checkForUpdatesRequested);
            auto *b = about.findChild<QAbstractButton *>(QStringLiteral("aboutCheckUpdates"));
            QVERIFY(b);
            QCOMPARE(b->text(), QStringLiteral("Check for Updates..."));
            b->click();
            QCOMPARE(req.count(), 1);
        }

        UpdateController::s_offerHook = {};
        UpdateController::s_messageHook = {};
        UpdateController::s_openUrlHook = {};
        app.stop();
    }

    // the first start after an update from a version before 5.0 (the bridge): one box, "Updated to
    // OctoMX <v> (from 4.5)." with the plain version numbers and nothing else
    void updatedFromPre50()
    {
        clearHooks();
        QList<UpdateController::Offer> offers;
        UpdateController::s_offerHook = [&](const UpdateController::Offer &o) { offers << o; return int(UpdateController::RemindLater); };
        UpdateController::setJustUpdatedForTests(QStringLiteral("4.5.0"), QStringLiteral(MX_VERSION_FULL));
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("updated45")));
        QTRY_COMPARE_WITH_TIMEOUT(offers.size(), 1, 5000);
        QTest::qWait(1600);
        QCOMPARE(offers.size(), 1);
        QCOMPARE(int(offers.first().kind), int(UpdateController::Kind::Updated));
        QCOMPARE(offers.first().text, QStringLiteral("Updated to OctoMX %1 (from 4.5).\n\nWhat's New shows the release notes in your web browser.")
                                          .arg(displayVersion(QStringLiteral(MX_VERSION_FULL))));
        app.stop();
        clearHooks();
    }

    void realOfferBox()
    {
        // the actual message box: classic, plain text, three buttons, Escape = Remind Me Later
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p2")));
        app.core->settings()->setValue(QString(keys::updates::Url), m_srv->url(QStringLiteral("/newer")));
        QStringList opened;
        UpdateController::s_openUrlHook = [&](const QString &u) { opened << u; };
        app.mw->checkForUpdates();
        QMessageBox *box = nullptr;
        QTRY_VERIFY((box = app.mw->findChild<QMessageBox *>(QStringLiteral("updateBox"))) && box->isVisible());
#ifndef Q_OS_MACOS   // [mac-1] Qt leaves the title of a message box empty on macOS (Apple's rule); the frame is native
        QCOMPARE(box->windowTitle(), QStringLiteral("OctoMX"));
#endif
        QCOMPARE(box->textFormat(), Qt::PlainText);
        QStringList texts;
        for (QAbstractButton *b : box->buttons())
            texts << b->text();
        texts.sort();
        QCOMPARE(texts, QStringList({"Open Download Page", "Remind Me Later", "Skip This Version"}));
        box->findChild<QAbstractButton *>(QStringLiteral("updateSkip"))->click();
        QTRY_VERIFY(!app.mw->findChild<QMessageBox *>(QStringLiteral("updateBox")) ||
                    !app.mw->findChild<QMessageBox *>(QStringLiteral("updateBox"))->isVisible());
        QCOMPARE(app.core->settings()->s(keys::updates::SkipVersion), QString::fromLatin1(bumped(1)).mid(1));
        QVERIFY(opened.isEmpty());
        UpdateController::s_openUrlHook = {};
        app.stop();
    }

    void automaticCheck()
    {
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p3")));
        UpdateController *uc = UpdateController::of(app.mw);
        Settings *s = app.core->settings();
        QList<UpdateController::Offer> offers;
        QStringList messages;
        UpdateController::s_offerHook = [&](const UpdateController::Offer &o) {
            offers << o;
            return int(UpdateController::RemindLater);
        };
        UpdateController::s_messageHook = [&](const QString &t) { messages << t; };
        // default address (GitHub) in a test window: never due, nothing sent
        QVERIFY(!uc->startCheckDue());
        s->setValue(QString(keys::updates::Url), m_srv->url(QStringLiteral("/newer")));
        QVERIFY(uc->startCheckDue());
        QSignalSpy done(uc, &UpdateController::checkFinished);
        uc->scheduleStartCheck(0);
        QVERIFY(done.wait(5000));
        QCOMPARE(offers.size(), 1);   // a newer version: the box
        QVERIFY(QDateTime::fromString(s->s(keys::updates::LastCheck), Qt::ISODate).isValid());
        QVERIFY(!uc->startCheckDue());   // at most once a day
        // a day later; the version was skipped: quiet
        s->setValue(QString(keys::updates::LastCheck), QDateTime::currentDateTimeUtc().addSecs(-25 * 3600).toString(Qt::ISODate));
        s->setValue(QString(keys::updates::SkipVersion), QString::fromLatin1(bumped(1)).mid(1));
        QVERIFY(uc->startCheckDue());
        uc->scheduleStartCheck(0);
        QVERIFY(done.wait(5000));
        QCOMPARE(offers.size(), 1);
        // failures and "up to date" are quiet in the automatic check (one log line)
        for (const char *p : {"/same", "/bad", "/rl403"}) {
            s->setValue(QString(keys::updates::LastCheck), QString());
            s->setValue(QString(keys::updates::NextTry), QString());   // [next-small] the wait after a failed one
            s->setValue(QString(keys::updates::Url), m_srv->url(QString::fromLatin1(p)));
            uc->scheduleStartCheck(0);
            QVERIFY(done.wait(5000));
        }
        QCOMPARE(offers.size(), 1);
        QCOMPARE(messages.size(), 0);
        // switched off: never due
        s->setValue(QString(keys::updates::LastCheck), QString());
        s->setValue(QString(keys::updates::Mode), QStringLiteral("off"));   // [upd-1] was updates/checkAtStart
        QVERIFY(!uc->startCheckDue());
        s->setValue(QString(keys::updates::Mode), QStringLiteral("auto"));
        // demo mode: never, not even with an address
        UpdateController::setDemoMode(true);
        QVERIFY(!uc->startCheckDue());
        m_srv->requests.clear();
        app.mw->checkForUpdates();
        QVERIFY(messages.last().contains(QStringLiteral("demo mode")));
        QCOMPARE(m_srv->requests.size(), 0);
        UpdateController::setDemoMode(false);
        // policy Off (what the app sets for demo cores) / On (normal profile)
        UpdateController::setPolicy(UpdateController::Policy::Off);
        QVERIFY(!uc->networkAllowed());
        UpdateController::setPolicy(UpdateController::Policy::On);
        QVERIFY(uc->networkAllowed());
        UpdateController::setPolicy(UpdateController::Policy::IfUrlSet);
        UpdateController::s_offerHook = {};
        UpdateController::s_messageHook = {};
        app.stop();
    }

    // [next-small] a failed automatic check (no internet yet at the start) is tried again after 5 minutes, 30 minutes,
    // then every 2 hours while OctoMX runs, and at the next start once its wait is over; never more often, also when
    // OctoMX is started many times an hour; at least an hour after GitHub's limit (HTTP 403 or 429); an answer counts
    // for 24 hours. On the clock of the test (UpdateController::s_clockHook), with the local server.
    void retryAfterFailedCheck()
    {
        const int oldStart = UpdateController::s_startDelayMs, oldLook = UpdateController::s_runningLookMs;
        UpdateController::s_startDelayMs = 0;
        UpdateController::s_runningLookMs = 3600 * 1000;   // only the looks this test makes
        // whole seconds: the times are kept as ISO 8601 text without milliseconds
        const QDateTime t0 = QDateTime::fromSecsSinceEpoch(QDateTime::currentSecsSinceEpoch(), QTimeZone::UTC);
        qint64 offset = 0;   // seconds after t0 on the test's clock
        UpdateController::s_clockHook = [&] { return t0.addSecs(offset); };
        struct Restore {   // also when a check fails: the hooks must not outlive this function's clock
            int start, look;
            ~Restore()
            {
                UpdateController::s_clockHook = {};
                UpdateController::s_offerHook = {};
                UpdateController::s_startDelayMs = start;
                UpdateController::s_runningLookMs = look;
            }
        } restore{oldStart, oldLook};
        UpdateController::s_offerHook = [](const UpdateController::Offer &) { return int(UpdateController::RemindLater); };
        const QString profile = m_dir.filePath(QStringLiteral("p-retry"));
        auto app = std::make_unique<uib::App>();
        app->start(profile);
        UpdateController *uc = UpdateController::of(app->mw);
        Settings *s = app->core->settings();
        auto requests = [this](const char *path) {
            int n = 0;
            for (const QByteArray &r : std::as_const(m_srv->requests))
                n += r.startsWith(QByteArray("GET ") + path + ' ');
            return n;
        };
        auto nextTry = [&] { return QDateTime::fromString(s->s(keys::updates::NextTry), Qt::ISODate); };
        s->setValue(QString(keys::updates::Mode), QStringLiteral("notify"));
        s->setValue(QString(keys::updates::LastCheck), QString());
        s->setValue(QString(keys::updates::NextTry), QString());
        s->setValue(QString(keys::updates::Failures), 0);
        s->setValue(QString(keys::updates::Url), m_srv->url(QStringLiteral("/missing")));   // no answer that counts
        m_srv->requests.clear();
        auto spy = std::make_unique<QSignalSpy>(uc, &UpdateController::checkFinished);
        // the check at the start fails: tried again in 5 minutes, not in a day
        QVERIFY(uc->startCheckDue());
        uc->checkNow(false);
        QCOMPARE(nextTry(), t0.addSecs(5 * 60));   // written before the answer: a program closed meanwhile waits too
        QVERIFY(spy->wait(5000));
        QCOMPARE(requests("/missing"), 1);
        QCOMPARE(s->i(keys::updates::Failures), 1);
        QVERIFY(s->s(keys::updates::LastCheck).isEmpty());
        QCOMPARE(nextTry(), t0.addSecs(5 * 60));
        {   // while OctoMX runs a timer looks when the 5 minutes are over (the hourly look would be too late)
            int armed = 0;
            for (QTimer *tm : uc->findChildren<QTimer *>(Qt::FindDirectChildrenOnly))
                armed += tm->isActive() && tm->isSingleShot() && tm->remainingTime() > 290 * 1000 && tm->remainingTime() <= 302 * 1000;
            QCOMPARE(armed, 1);
        }
        // while running: not before the wait is over, then once; 30 minutes after the second, 2 hours after the third
        // and every 2 hours after that
        struct Step { qint64 at; int failures; qint64 wait; };
        const QList<Step> steps{{5 * 60, 2, 30 * 60}, {35 * 60, 3, 2 * 3600}, {35 * 60 + 2 * 3600, 4, 2 * 3600}, {35 * 60 + 4 * 3600, 5, 2 * 3600}};
        for (const Step &st : steps) {
            offset = st.at - 1;
            for (int i = 0; i < 3; ++i)
                uc->lookWhileRunning();
            QCOMPARE(requests("/missing"), st.failures - 1);
            offset = st.at;
            uc->lookWhileRunning();
            QVERIFY(spy->wait(5000));
            QCOMPARE(requests("/missing"), st.failures);
            QCOMPARE(s->i(keys::updates::Failures), st.failures);
            QCOMPARE(nextTry(), t0.addSecs(st.at + st.wait));
            for (int i = 0; i < 3; ++i)
                uc->lookWhileRunning();
            QTest::qWait(50);
            QCOMPARE(requests("/missing"), st.failures);
        }
        const qint64 lastAt = steps.last().at;
        // started many times within the wait: no check at any start (the wait is in the profile)
        spy.reset();
        app->stop();
        for (int i = 0; i < 6; ++i) {
            offset = lastAt + 10 * 60 * (i + 1);   // six starts an hour
            app = std::make_unique<uib::App>();
            app->start(profile);
            QTest::qWait(100);
            QCoreApplication::processEvents();
            QCOMPARE(requests("/missing"), 5);
            app->stop();
        }
        // the first start after the wait: at once
        offset = lastAt + 2 * 3600;
        app = std::make_unique<uib::App>();
        app->start(profile);
        uc = UpdateController::of(app->mw);
        s = app->core->settings();
        QTRY_COMPARE(requests("/missing"), 6);
        QTRY_COMPARE(s->i(keys::updates::Failures), 6);
        QTRY_VERIFY(!uc->isChecking());
        spy = std::make_unique<QSignalSpy>(uc, &UpdateController::checkFinished);
        // GitHub's limit: at least an hour, also after a single failure
        for (const char *path : {"/rl403", "/rl429"}) {
            s->setValue(QString(keys::updates::Failures), 0);
            s->setValue(QString(keys::updates::NextTry), QString());
            s->setValue(QString(keys::updates::Url), m_srv->url(QString::fromLatin1(path)));
            const int before = requests(path);
            uc->lookWhileRunning();
            QVERIFY(spy->wait(5000));
            QCOMPARE(requests(path), before + 1);
            QCOMPARE(s->i(keys::updates::Failures), 1);
            QCOMPARE(nextTry(), t0.addSecs(offset + 3600));
            offset += 3599;
            uc->lookWhileRunning();
            QTest::qWait(50);
            QCOMPARE(requests(path), before + 1);
            offset += 1;
            QVERIFY(uc->startCheckDue());
        }
        // an answer counts for 24 hours and ends the count of failures
        s->setValue(QString(keys::updates::Url), m_srv->url(QStringLiteral("/same")));
        uc->lookWhileRunning();
        QVERIFY(spy->wait(5000));
        QCOMPARE(requests("/same"), 1);
        QCOMPARE(s->i(keys::updates::Failures), 0);
        QVERIFY(s->s(keys::updates::NextTry).isEmpty());
        QCOMPARE(QDateTime::fromString(s->s(keys::updates::LastCheck), Qt::ISODate), t0.addSecs(offset));
        const qint64 answered = offset;
        offset = answered + 24 * 3600 - 1;
        uc->lookWhileRunning();
        QTest::qWait(50);
        QCOMPARE(requests("/same"), 1);
        offset = answered + 24 * 3600;
        QVERIFY(uc->startCheckDue());
        // a wait further ahead than any (a clock that was set back) does not hold
        s->setValue(QString(keys::updates::LastCheck), QString());
        s->setValue(QString(keys::updates::NextTry), t0.addSecs(offset + 3 * 3600 + 1).toString(Qt::ISODate));
        QVERIFY(uc->startCheckDue());
        s->setValue(QString(keys::updates::NextTry), t0.addSecs(offset + 2 * 3600).toString(Qt::ISODate));
        QVERIFY(!uc->startCheckDue());
        spy.reset();
        app->stop();
    }

    // [res-1] a program that keeps running checks again once a day: it looks every s_runningLookMs (an hour)
    // whether a day has passed since the last automatic check. Never more than one check for a clock that
    // jumped, never while a box of ours is open, never with the mode "off"; a box found while the window
    // is in the tray or minimized waits for the window (one tray message meanwhile).
    void checkWhileRunning()
    {
        static QStringList logged;
        static QtMessageHandler prev = nullptr;
        logged.clear();
        prev = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &ctx, const QString &m) {
            if (m.contains(QLatin1String("checking for updates")))
                logged << m;
            if (prev)
                prev(type, ctx, m);
        });
        const int oldStart = UpdateController::s_startDelayMs, oldLook = UpdateController::s_runningLookMs;
        UpdateController::s_startDelayMs = 3600 * 1000;   // only the looks while running in this test
        UpdateController::s_runningLookMs = 30;
        TrayController::setTrayAvailableOverride(1);
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p-run")));
        UpdateController *uc = UpdateController::of(app.mw);
        Settings *s = app.core->settings();
        QList<UpdateController::Offer> offers;
        UpdateController::s_offerHook = [&](const UpdateController::Offer &o) {
            offers << o;
            return int(UpdateController::RemindLater);
        };
        QStringList balloons;
        UpdateController::s_balloonHook = [&](const QString &t) { balloons << t; };
        const auto lastCheck = [s] { return QDateTime::fromString(s->s(keys::updates::LastCheck), Qt::ISODate); };
        const auto setLast = [s](qint64 secs) {
            s->setValue(QString(keys::updates::LastCheck), QDateTime::currentDateTimeUtc().addSecs(secs).toString(Qt::ISODate));
        };
        const auto requests = [this] {
            int n = 0;
            for (const QByteArray &r : std::as_const(m_srv->requests))
                n += r.startsWith("GET /newer ");
            return n;
        };
        s->setValue(QString(keys::updates::Mode), QStringLiteral("notify"));
        s->setValue(QString(keys::updates::SkipVersion), QString());
        s->setValue(QString(keys::updates::Url), m_srv->url(QStringLiteral("/newer")));
        m_srv->requests.clear();
        QSignalSpy done(uc, &UpdateController::checkFinished);
        // checked an hour ago: the looks find nothing due
        setLast(-3600);
        for (int i = 0; i < 5; ++i)
            uc->lookWhileRunning();
        QCOMPARE(requests(), 0);
        // a day has passed while the program ran: the timer's look checks, once
        setLast(-25 * 3600);
        QVERIFY2(done.wait(5000), "no check while running");
        QCOMPARE(requests(), 1);
        QCOMPARE(offers.size(), 1);
        QCOMPARE(int(offers.first().kind), int(UpdateController::Kind::Notify));
        QVERIFY(qAbs(lastCheck().secsTo(QDateTime::currentDateTimeUtc())) < 60);
        QVERIFY2(logged.size() == 1 && logged.first().contains(QLatin1String("(while running, mode notify)")), qPrintable(logged.join('|')));
        QTest::qWait(200);   // the timer's looks go on
        for (int i = 0; i < 5; ++i)
            uc->lookWhileRunning();
        QCOMPARE(requests(), 1);
        // a clock that was set back (the last check 3 days ahead): one check, not one per look
        setLast(3 * 24 * 3600);
        QVERIFY(done.wait(5000));
        QCOMPARE(requests(), 2);
        QTest::qWait(200);
        for (int i = 0; i < 5; ++i)
            uc->lookWhileRunning();
        QCOMPARE(requests(), 2);
        // "off" never checks by itself
        s->setValue(QString(keys::updates::Mode), QStringLiteral("off"));
        setLast(-25 * 3600);
        QTest::qWait(200);
        for (int i = 0; i < 5; ++i)
            uc->lookWhileRunning();
        QCOMPARE(requests(), 2);
        // the window in the tray: the box waits, one tray message says what it is; the box when the window returns
        TrayController *tray = TrayController::of(app.mw);
        QVERIFY(tray);
        tray->hideToTray();
        QVERIFY(tray->isHiddenToTray());
        s->setValue(QString(keys::updates::Mode), QStringLiteral("notify"));
        QVERIFY(done.wait(5000));
        QCOMPARE(requests(), 3);
        QCOMPARE(offers.size(), 2);
        QCOMPARE(balloons.size(), 1);
        QVERIFY2(balloons.first().startsWith(QStringLiteral("OctoMX %1 is available (you have").arg(displayVersion(QString::fromLatin1(bumped(1)).mid(1)))),
                 qPrintable(balloons.first()));
        setLast(-25 * 3600);   // a waiting box: no second check, no second message
        QTest::qWait(200);
        uc->lookWhileRunning();
        QCOMPARE(requests(), 3);
        QCOMPARE(balloons.size(), 1);
        setLast(-3600);
        tray->restore();
        QTRY_COMPARE(offers.size(), 3);
        QCOMPARE(int(offers.last().kind), int(UpdateController::Kind::Notify));
        // minimized: the same
        app.mw->showMinimized();
        QTRY_VERIFY(app.mw->isMinimized());
        setLast(-25 * 3600);
        QVERIFY(done.wait(5000));
        QCOMPARE(requests(), 4);
        QCOMPARE(offers.size(), 3);
        QCOMPARE(balloons.size(), 2);
        app.mw->showNormal();
        QTRY_COMPARE(offers.size(), 4);
        // a real box still open: no second one, no check
        UpdateController::s_offerHook = {};
        setLast(-25 * 3600);
        QVERIFY(done.wait(5000));
        QCOMPARE(requests(), 5);
        const auto boxes = [] {
            int n = 0;
            for (QWidget *w : QApplication::topLevelWidgets())
                n += w->objectName() == QLatin1String("updateBox") && w->isVisible();
            return n;
        };
        QTRY_COMPARE(boxes(), 1);
        setLast(-25 * 3600);
        QTest::qWait(200);
        for (int i = 0; i < 5; ++i)
            uc->lookWhileRunning();
        QCOMPARE(requests(), 5);
        QCOMPARE(boxes(), 1);
        for (QWidget *w : QApplication::topLevelWidgets())
            if (w->objectName() == QLatin1String("updateBox"))
                w->close();
        UpdateController::s_balloonHook = {};
        app.stop();
        TrayController::setTrayAvailableOverride(-1);
        UpdateController::s_startDelayMs = oldStart;
        UpdateController::s_runningLookMs = oldLook;
        qInstallMessageHandler(prev);
    }

    // ================================================================== [upd-1] self-update
private:
    // an installed package of this version (+ the user's files) and a published newer release
    struct Inst {
        QString prog;
        mx::upd::Layout layout;
        QString newVersion;
        QMap<QString, QByteArray> newFiles;
        mx::upd::Manifest newM;
        QByteArray archive;
    };
    Inst install(const QString &name)
    {
        Inst in;
        const QString root = m_dir.filePath(name);
        QDir(root).removeRecursively();
        in.prog = QDir(root).filePath(QStringLiteral("OctoMX"));
        const QString cur = QStringLiteral(MX_VERSION_FULL);
        upd1::writePackage(in.prog, cur, upd1::packageFiles(cur));
        upd1::writeFile(QDir(in.prog).filePath(QStringLiteral("portable.txt")), "portable\n");
        upd1::writeFile(QDir(in.prog).filePath(QStringLiteral("profile/settings.json")), "{}");
        upd1::writeFile(QDir(in.prog).filePath(QStringLiteral("downloads/a.ogg")), "music");
        const bool win = mx::upd::platformTag() == QLatin1String("win64");
        in.layout = mx::upd::detectLayout(win ? in.prog : QDir(in.prog).filePath(QStringLiteral("bin")));
        in.newVersion = QString::fromLatin1(bumped(1)).mid(1);
        in.newFiles = upd1::packageFiles(in.newVersion, {{QStringLiteral("whatsnew.txt"), "new"}});
        const QString src = QDir(QDir(root).filePath(QStringLiteral("src"))).filePath(mx::upd::packageDirName(in.newVersion));
        in.newM = upd1::writePackage(src, in.newVersion, in.newFiles);
        in.archive = upd1::makeArchive(src);
        return in;
    }
    // /<p>/latest answers the release with its assets on this server
    void serve(const QString &p, const Inst &in, bool sign = true, const QByteArray &served = QByteArray())
    {
        const QString name = mx::upd::archiveName(in.newVersion);
        // [pkg-1] the Debian package is one more line and one more asset of the release
        const QString deb = QStringLiteral("octomx_%1_amd64.deb").arg(displayVersion(in.newVersion));
        const QByteArray debBytes("!<arch>\nnot a real package\n");
        const QByteArray sums = upd1::sha256Hex(in.archive) + "  " + name.toUtf8() + "\n" + upd1::sha256Hex(debBytes) + "  " +
                                deb.toUtf8() + "\n";
        m_up->routes.insert(p + QStringLiteral("/a/") + deb, upd1::Route{200, debBytes, {}, false});
        m_up->routes.insert(p + QStringLiteral("/a/") + name, upd1::Route{200, served.isEmpty() ? in.archive : served, {}, true});
        m_up->routes.insert(p + QStringLiteral("/a/SHA256SUMS"), upd1::Route{200, sums, {}, false});
        m_up->routes.insert(p + QStringLiteral("/a/SHA256SUMS.sig"), upd1::Route{200, m_key.sign(sums), {}, false});
        QList<QPair<QString, QString>> assets = {{deb, m_up->url(p + QStringLiteral("/a/") + deb)},
                                                 {name, m_up->url(p + QStringLiteral("/a/") + name)},
                                                 {QStringLiteral("SHA256SUMS"), m_up->url(p + QStringLiteral("/a/SHA256SUMS"))}};
        if (sign)
            assets << qMakePair(QStringLiteral("SHA256SUMS.sig"), m_up->url(p + QStringLiteral("/a/SHA256SUMS.sig")));
        m_up->routes.insert(p + QStringLiteral("/latest"), upd1::Route{200, upd1::releaseJson(QStringLiteral("v") + in.newVersion, assets), {}, false});
    }
    ReleaseInfo offersRelease(const Inst &in) const
    {
        ReleaseInfo r;
        const QString name = mx::upd::archiveName(in.newVersion);
        parseLatestRelease(upd1::releaseJson(QStringLiteral("v") + in.newVersion,
                                             {{name, m_up->url(QStringLiteral("/pkg/a/") + name)},
                                              {QStringLiteral("SHA256SUMS"), m_up->url(QStringLiteral("/pkg/a/SHA256SUMS"))},
                                              {QStringLiteral("SHA256SUMS.sig"), m_up->url(QStringLiteral("/pkg/a/SHA256SUMS.sig"))}}),
                           &r);
        return r;
    }
    int debRequests(const QString &p, const Inst &in) const
    {
        return m_up->count(p + QStringLiteral("/a/octomx_%1_amd64.deb").arg(displayVersion(in.newVersion)));
    }
    void clearHooks()
    {
        UpdateController::s_offerHook = {};
        UpdateController::s_messageHook = {};
        UpdateController::s_openUrlHook = {};
        UpdateController::s_balloonHook = {};
        UpdateController::s_startHook = {};
        UpdateController::s_quitHook = {};
        UpdateController::resetLayout();
    }
    upd1::Key m_key;
    upd1::Server *m_up = nullptr;

private slots:
    void autoModeRestartNow()
    {
#ifdef Q_OS_MACOS
        QSKIP("the macOS version does not install updates by itself (macNotifyNamesTheFile covers its box)");
#endif
        if (!m_up) {
            m_key = upd1::Key::make(true);
            m_up = new upd1::Server;
        }
        Inst in = install(QStringLiteral("auto"));
        QVERIFY2(in.layout.ok, qPrintable(in.layout.why));
        UpdateController::setLayoutForTests(in.layout);
        UpdateController::setRestartArguments({QStringLiteral("--profile"), QStringLiteral("/p"), QStringLiteral("--minimized"),
                                               QStringLiteral("--language"), QStringLiteral("en")});
        serve(QStringLiteral("/auto"), in);
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p-auto")));
        UpdateController *uc = UpdateController::of(app.mw);
        Settings *s = app.core->settings();
        QCOMPARE(uc->mode(), QStringLiteral("auto"));   // the default
        s->setValue(QString(keys::updates::Url), m_up->url(QStringLiteral("/auto/latest")));
        QList<UpdateController::Offer> offers;
        UpdateController::s_offerHook = [&](const UpdateController::Offer &o) {
            offers << o;
            return o.kind == UpdateController::Kind::Ready ? int(UpdateController::RestartNow) : int(UpdateController::RemindLater);
        };
        bool quit = false;
        UpdateController::s_quitHook = [&] { quit = true; };
        QString startedExe;
        QStringList startedArgs;
        UpdateController::s_startHook = [&](const QString &exe, const QStringList &args) {
            startedExe = exe;
            startedArgs = args;
            return true;
        };
        QSignalSpy ready(uc, &UpdateController::updateReady);
        uc->scheduleStartCheck(0);
        QVERIFY(ready.wait(30000));
        // quiet: the first box the user sees is "ready to install"
        QCOMPARE(offers.size(), 1);
        QCOMPARE(int(offers.first().kind), int(UpdateController::Kind::Ready));
        QVERIFY2(offers.first().text.startsWith(QStringLiteral("OctoMX %1 is ready to install").arg(displayVersion(in.newVersion))),
                 qPrintable(offers.first().text));
        QVERIFY(offers.first().text.contains(QStringLiteral("* Updates that install themselves")));
        QVERIFY(offers.first().text.contains(QStringLiteral("signature")));
        QVERIFY(quit);   // Restart Now asked OctoMX to close; nothing is installed while it runs
        QVERIFY(UpdateController::hasPendingInstall());
        QVERIFY(uc->statusLine().contains(QStringLiteral("ready to install")));
        QVERIFY(QFileInfo::exists(mx::upd::stageDirFor(in.prog, in.newVersion)));
        QVERIFY(mx::upd::verifyTree(in.prog, in.layout.manifest));   // the old version is still in place
        QCOMPARE(debRequests(QStringLiteral("/auto"), in), 0);       // [pkg-1] the extra asset is never fetched
        app.stop();
        // [lang-1] review 2: a new interface language was chosen in this run too (Restart Now in Settings, the
        // start left to the update): the language forced for this run is not handed on
        setRestartStartedForTest(0);
        // what main.cpp does after the core has shut down
        QVERIFY(UpdateController::finishOnExit());
        QCOMPARE(startedExe, in.layout.exe);
        QCOMPARE(startedArgs, QStringList({QStringLiteral("--profile"), QStringLiteral("/p"), QStringLiteral("--minimized")}));
        setRestartStartedForTest(-1);
        QString why;
        QVERIFY2(mx::upd::verifyTree(in.prog, in.newM, &why), qPrintable(why));
        QCOMPARE(upd1::readFile(QDir(in.prog).filePath(QStringLiteral("portable.txt"))), QByteArray("portable\n"));
        QCOMPARE(upd1::readFile(QDir(in.prog).filePath(QStringLiteral("downloads/a.ogg"))), QByteArray("music"));
        QVERIFY(QFileInfo::exists(QDir(in.prog).filePath(QStringLiteral("profile/settings.json"))));
        // the next start removes the old files and knows it was updated
        const mx::upd::Recovery rec = mx::upd::recoverInstall(in.prog);
        QCOMPARE(int(rec.what), int(mx::upd::Recovery::Cleaned));
        QCOMPARE(rec.to, in.newVersion);
        QVERIFY(!QFileInfo::exists(mx::upd::oldDirFor(in.prog, QStringLiteral(MX_VERSION_FULL))));
        clearHooks();
    }

    void askModeUpdateNowLater()
    {
#ifdef Q_OS_MACOS
        QSKIP("the macOS version does not install updates by itself (macNotifyNamesTheFile covers its box)");
#endif
        Inst in = install(QStringLiteral("ask"));
        UpdateController::setLayoutForTests(in.layout);
        serve(QStringLiteral("/ask"), in);
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p-ask")));
        UpdateController *uc = UpdateController::of(app.mw);
        Settings *s = app.core->settings();
        s->setValue(QString(keys::updates::Mode), QStringLiteral("ask"));
        s->setValue(QString(keys::updates::Url), m_up->url(QStringLiteral("/ask/latest")));
        QList<UpdateController::Offer> offers;
        UpdateController::s_offerHook = [&](const UpdateController::Offer &o) {
            offers << o;
            return o.kind == UpdateController::Kind::Ask ? int(UpdateController::UpdateNow) : int(UpdateController::InstallLater);
        };
        QStringList balloons;
        UpdateController::s_balloonHook = [&](const QString &t) { balloons << t; };
        bool started = false;
        UpdateController::s_startHook = [&](const QString &, const QStringList &) { return started = true; };
        QSignalSpy ready(uc, &UpdateController::updateReady);
        QSignalSpy done(uc, &UpdateController::checkFinished);
        uc->scheduleStartCheck(0);   // the check at start: ask mode offers Update Now
        QVERIFY(ready.wait(30000));
        QCOMPARE(offers.size(), 2);
        QCOMPARE(int(offers.at(0).kind), int(UpdateController::Kind::Ask));
        QVERIFY(offers.at(0).text.contains(QStringLiteral("Update Now downloads it")));
        QCOMPARE(int(offers.at(1).kind), int(UpdateController::Kind::Ready));
        QCOMPARE(balloons.size(), 1);
        QVERIFY(balloons.first().contains(QStringLiteral("will be installed when you close OctoMX")));
        // Help > Check for Updates... again: the ready box again, but no second balloon
        app.mw->checkForUpdates();
        QVERIFY(done.wait(5000));
        QCOMPARE(offers.size(), 3);
        QCOMPARE(int(offers.at(2).kind), int(UpdateController::Kind::Ready));
        QCOMPARE(balloons.size(), 1);
        app.stop();
        QVERIFY(!UpdateController::finishOnExit());   // installed, no restart (Later)
        QVERIFY(!started);
        QVERIFY(mx::upd::verifyTree(in.prog, in.newM));
        clearHooks();
    }

    void notifyModeAndRefusals()
    {
#ifdef Q_OS_MACOS
        QSKIP("the macOS version does not install updates by itself (macNotifyNamesTheFile covers its box)");
#endif
        Inst in = install(QStringLiteral("ref"));
        UpdateController::setLayoutForTests(in.layout);
        const QString name = mx::upd::archiveName(in.newVersion);
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p-ref")));
        UpdateController *uc = UpdateController::of(app.mw);
        Settings *s = app.core->settings();
        QList<UpdateController::Offer> offers;
        UpdateController::s_offerHook = [&](const UpdateController::Offer &o) {
            offers << o;
            return int(UpdateController::RemindLater);
        };
        QSignalSpy done(uc, &UpdateController::checkFinished);
        QSignalSpy failed(uc, &UpdateController::updateFailed);
        auto check = [&](const QString &p) {
            s->setValue(QString(keys::updates::Url), m_up->url(p + QStringLiteral("/latest")));
            s->setValue(QString(keys::updates::LastCheck), QString());
            uc->scheduleStartCheck(0);
            return done.wait(10000);
        };
        // notify: exactly the 4.1 box, nothing downloaded
        serve(QStringLiteral("/n"), in);
        s->setValue(QString(keys::updates::Mode), QStringLiteral("notify"));
        QVERIFY(check(QStringLiteral("/n")));
        QCOMPARE(int(offers.last().kind), int(UpdateController::Kind::Notify));
        QVERIFY(offers.last().reason.isEmpty());
        QVERIFY(offers.last().text.contains(QStringLiteral("does not download or install anything by itself")));
        QCOMPARE(m_up->count(QStringLiteral("/n/a/SHA256SUMS")), 0);
        s->setValue(QString(keys::updates::Mode), QStringLiteral("auto"));
        // a tampered archive: refused after the download, the download page offered with the reason
        QByteArray bad = in.archive;
        bad[bad.size() / 3] = char(bad[bad.size() / 3] ^ 0x20);
        serve(QStringLiteral("/t"), in, true, bad);
        QVERIFY(check(QStringLiteral("/t")));
        QVERIFY(failed.wait(20000));
        QCOMPARE(int(offers.last().kind), int(UpdateController::Kind::Notify));
        QVERIFY2(offers.last().reason.contains(QStringLiteral("changed or damaged")), qPrintable(offers.last().reason));
        QVERIFY(!UpdateController::hasPendingInstall());
        QVERIFY(mx::upd::verifyTree(in.prog, in.layout.manifest));
        // an unsigned release: never downloaded
        serve(QStringLiteral("/u"), in, false);
        QVERIFY(check(QStringLiteral("/u")));
        QCOMPARE(int(offers.last().kind), int(UpdateController::Kind::Notify));
        QVERIFY(offers.last().reason.contains(QStringLiteral("not signed")));
        QCOMPARE(m_up->count(QStringLiteral("/u/a/") + name), 0);
        // a folder OctoMX cannot write to / not one of our packages
        mx::upd::Layout ro = in.layout;
        ro.ok = false;
        ro.why = QStringLiteral("OctoMX cannot write to its folder C:\\Program Files\\OctoMX (test)");
        UpdateController::setLayoutForTests(ro);
        serve(QStringLiteral("/w"), in);
        QVERIFY(check(QStringLiteral("/w")));
        QVERIFY(offers.last().reason.contains(QStringLiteral("cannot write")));
        QVERIFY(offers.last().text.contains(QStringLiteral("Open Download Page")));
        QCOMPARE(m_up->count(QStringLiteral("/w/a/SHA256SUMS")), 0);
        UpdateController::setLayoutForTests(in.layout);
        // a downgrade offered by the server: "latest version", never downloaded
        const int n = int(offers.size());
        m_up->routes.insert(QStringLiteral("/old/latest"), upd1::Route{200, upd1::releaseJson(QString::fromLatin1(bumped(-1)), {}), {}, false});
        QVERIFY(check(QStringLiteral("/old")));
        QCOMPARE(int(offers.size()), n);
        // ... and a release older or equal is never installed, whatever asks for it
        ReleaseInfo same;
        QVERIFY(parseLatestRelease(upd1::releaseJson(QStringLiteral("v") + QStringLiteral(MX_VERSION_FULL), {{name, m_up->url(QStringLiteral("/n/a/") + name)}}), &same));
        QString why;
        QVERIFY(!uc->canAutoInstall(same, &why));
        QVERIFY(why.contains(QStringLiteral("newer")));
        uc->startUpdate(same, true);
        QVERIFY(failed.count() >= 2);
        QCOMPARE(int(uc->state()), int(UpdateController::State::Idle));
        app.stop();
        QVERIFY(!UpdateController::finishOnExit());
        QVERIFY(mx::upd::verifyTree(in.prog, in.layout.manifest));
        clearHooks();
    }

    // [mac-1] the Mac: the check finds the release, the box offers the download page and names the
    // macOS file, nothing is downloaded, in every mode (auto / ask behave like notify)
    void macNotifyNamesTheFile()
    {
#ifndef Q_OS_MACOS
        QSKIP("macOS only");
#else
        if (!m_up) {
            m_key = upd1::Key::make(true);
            m_up = new upd1::Server;
        }
        Inst in = install(QStringLiteral("mac"));
        QVERIFY(!in.layout.ok);   // a folder of the Mac: never installed by the program
        UpdateController::setLayoutForTests(in.layout);
        const QString name = mx::upd::archiveName(in.newVersion);
        QVERIFY2(name.endsWith(QLatin1String("-macos-universal.zip")) || name.contains(QLatin1String("-macos-")), qPrintable(name));
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p-mac")));
        UpdateController *uc = UpdateController::of(app.mw);
        Settings *s = app.core->settings();
        QCOMPARE(uc->mode(), QStringLiteral("notify"));   // the default on macOS
        QList<UpdateController::Offer> offers;
        UpdateController::s_offerHook = [&](const UpdateController::Offer &o) {
            offers << o;
            return int(UpdateController::RemindLater);
        };
        QSignalSpy done(uc, &UpdateController::checkFinished);
        serve(QStringLiteral("/mac"), in);
        for (const char *mode : {"notify", "auto", "ask"}) {
            s->setValue(QString(keys::updates::Mode), QString::fromLatin1(mode));
            s->setValue(QString(keys::updates::Url), m_up->url(QStringLiteral("/mac/latest")));
            s->setValue(QString(keys::updates::LastCheck), QString());
            uc->scheduleStartCheck(0);
            QVERIFY2(done.wait(10000), mode);
            QVERIFY2(!offers.isEmpty(), mode);
            QCOMPARE(int(offers.last().kind), int(UpdateController::Kind::Notify));
            QVERIFY2(offers.last().text.contains(QStringLiteral("The file for this Mac on the download page: ") + name), qPrintable(offers.last().text));
            if (qstrcmp(mode, "notify") != 0)
                QVERIFY2(offers.last().reason.contains(QStringLiteral("does not install updates by itself")), qPrintable(offers.last().reason));
            QVERIFY(!offers.last().pageUrl.isEmpty());
        }
        QCOMPARE(m_up->count(QStringLiteral("/mac/a/SHA256SUMS")), 0);
        QCOMPARE(m_up->count(QStringLiteral("/mac/a/") + name), 0);
        QVERIFY(!UpdateController::hasPendingInstall());
        app.stop();
        clearHooks();
#endif
    }

    // [pkg-1] installed by a system package: the classic box with the package manager's command in
    // every mode and for Help > Check for Updates..., nothing downloaded, nothing staged or installed
    void systemPackageNotifiesOnly()
    {
#ifdef Q_OS_MACOS
        QSKIP("no system package on macOS");
#endif
        if (!m_up) {
            m_key = upd1::Key::make(true);
            m_up = new upd1::Server;
        }
        Inst in = install(QStringLiteral("syspkg"));
        QVERIFY(upd1::writeFile(QDir(in.prog).filePath(QString::fromLatin1(mx::upd::kSystemPackageMarker)),
                                "manager apt\npackage octomx\nupgrade sudo apt update && sudo apt upgrade\n"));
        const bool win = mx::upd::platformTag() == QLatin1String("win64");
        const mx::upd::Layout lay = mx::upd::detectLayout(win ? in.prog : QDir(in.prog).filePath(QStringLiteral("bin")));
        QVERIFY(!lay.ok && lay.systemPackage.installed);
        UpdateController::setLayoutForTests(lay);
        serve(QStringLiteral("/pkg"), in);
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p-pkg")));
        UpdateController *uc = UpdateController::of(app.mw);
        Settings *s = app.core->settings();
        s->setValue(QString(keys::updates::Url), m_up->url(QStringLiteral("/pkg/latest")));
        QList<UpdateController::Offer> offers;
        UpdateController::s_offerHook = [&](const UpdateController::Offer &o) {
            offers << o;
            return int(UpdateController::RemindLater);
        };
        QSignalSpy done(uc, &UpdateController::checkFinished);
        const QString want = QStringLiteral("This OctoMX was installed by a system package (apt), so the package manager installs new "
                                            "versions: OctoMX does not download or replace its own files. Use the system's software "
                                            "updates, or in a terminal:\nsudo apt update && sudo apt upgrade");
        for (const char *mode : {"auto", "ask", "notify", "manual"}) {
            s->setValue(QString(keys::updates::LastCheck), QString());
            if (qstrcmp(mode, "manual") == 0) {
                app.mw->checkForUpdates();   // Help > Check for Updates...
            } else {
                s->setValue(QString(keys::updates::Mode), QString::fromLatin1(mode));
                uc->scheduleStartCheck(0);
            }
            QVERIFY2(done.wait(10000), mode);
            QVERIFY2(!offers.isEmpty(), mode);
            const UpdateController::Offer &o = offers.last();
            QCOMPARE(int(o.kind), int(UpdateController::Kind::Notify));
            QCOMPARE(o.reason, want);
            QVERIFY2(o.text.startsWith(QStringLiteral("OctoMX %1 is available (you have %2).")
                                           .arg(displayVersion(in.newVersion), displayVersion(QStringLiteral(MX_VERSION_FULL)))),
                     qPrintable(o.text));
            QVERIFY2(o.text.endsWith(want + QStringLiteral("\n\nOpen Download Page shows the release in your web browser.")),
                     qPrintable(o.text));
            QVERIFY(!o.pageUrl.isEmpty());
            offers.clear();
        }
        // nothing was downloaded, staged or installed
        QCOMPARE(m_up->count(QStringLiteral("/pkg/a/SHA256SUMS")), 0);
        QCOMPARE(m_up->count(QStringLiteral("/pkg/a/") + mx::upd::archiveName(in.newVersion)), 0);
        QCOMPARE(debRequests(QStringLiteral("/pkg"), in), 0);
        QCOMPARE(int(uc->state()), int(UpdateController::State::Idle));
        QVERIFY(!UpdateController::hasPendingInstall());
        QVERIFY(!QFileInfo::exists(mx::upd::stageDirFor(in.prog, in.newVersion)));
        QString why;
        QVERIFY(!uc->canAutoInstall(offersRelease(in), &why));
        QCOMPARE(why, want);
        // Settings > Miscellaneous > System Integration: the self-update choices disabled with the reason,
        // "Only tell me" shown for the stored "auto" / "ask", the note with the command in its tool tip
        s->setValue(QString(keys::updates::Mode), QStringLiteral("auto"));
        {
            SettingsDialog d(app.core, app.mw);
            QVERIFY(d.showPage(QStringLiteral("misc/system")));
            auto radio = [&](const char *m) { return d.findChild<QRadioButton *>(QStringLiteral("set_updates_mode_") + QString::fromLatin1(m)); };
            for (const char *m : {"auto", "ask"}) {
                QVERIFY2(radio(m), m);
                QVERIFY2(!radio(m)->isEnabled(), m);
                QVERIFY2(!radio(m)->isChecked(), m);
                QVERIFY2(radio(m)->toolTip().contains(QStringLiteral("installed by a system package")), m);
            }
            QVERIFY(radio("notify") && radio("notify")->isEnabled() && radio("notify")->isChecked());
            QVERIFY(radio("off") && radio("off")->isEnabled() && !radio("off")->isChecked());
            QVERIFY(!radio("notify")->toolTip().isEmpty());
            auto *note = d.findChild<WrapLabel *>(QStringLiteral("updatesSystemPackage"));
            QVERIFY(note);
            QFont nf;
            int np = 0;
            QStringList nl;
            QVERIFY(note->fitText(&nf, &np, &nl));   // the whole text fits its place
            QCOMPARE(note->text(), QStringLiteral("Installed by a system package (apt): its package manager installs new versions."));
            QVERIFY(note->toolTip().contains(QStringLiteral("sudo apt update && sudo apt upgrade")));
            // Do not check / Only tell me still work
            radio("off")->click();
            QCOMPARE(s->s(keys::updates::Mode), QStringLiteral("off"));
            QVERIFY(!radio("notify")->isChecked());
            radio("notify")->click();
            QCOMPARE(s->s(keys::updates::Mode), QStringLiteral("notify"));
            QVERIFY(radio("notify")->isChecked() && !radio("off")->isChecked() && !radio("auto")->isChecked());
            s->setValue(QString(keys::updates::Mode), QStringLiteral("ask"));
            QVERIFY(radio("notify")->isChecked() && !radio("ask")->isChecked());
            if (!qEnvironmentVariableIsEmpty("MX_PKG_SHOTS"))   // pictures for the review
                d.grab().save(qEnvironmentVariable("MX_PKG_SHOTS") + QStringLiteral("/settings-updates-package.png"));
        }
        // the real box (the classic message box with the reason)
        {
            UpdateController::s_offerHook = {};
            UpdateChecker::Result r;
            r.outcome = UpdateChecker::Outcome::Newer;
            r.release = offersRelease(in);
            r.release.body = QStringLiteral("## In this release\n\n* A package for Debian and Ubuntu\n");
            r.current = QStringLiteral(MX_VERSION_FULL);
            uc->showResult(r, true);
            QWidget *box = nullptr;
            QTRY_VERIFY((box = app.mw->findChild<QMessageBox *>(QStringLiteral("updateBox"))) && box->isVisible());
            auto *mb = static_cast<QMessageBox *>(box);
            QVERIFY(mb->text().contains(QStringLiteral("sudo apt update && sudo apt upgrade")));
            for (const char *b : {"updateOpen", "updateLater", "updateSkip"})
                QVERIFY2(box->findChild<QAbstractButton *>(QString::fromLatin1(b)) &&
                             !box->findChild<QAbstractButton *>(QString::fromLatin1(b))->toolTip().isEmpty(), b);
            if (!qEnvironmentVariableIsEmpty("MX_PKG_SHOTS"))
                box->grab().save(qEnvironmentVariable("MX_PKG_SHOTS") + QStringLiteral("/update-box-package.png"));
            box->findChild<QAbstractButton *>(QStringLiteral("updateLater"))->click();
        }
        app.stop();
        QVERIFY(!UpdateController::finishOnExit());
        QVERIFY(mx::upd::verifyTree(in.prog, in.layout.manifest));
        clearHooks();
    }

    void readySkipThisVersion()
    {
#ifdef Q_OS_MACOS
        QSKIP("the macOS version does not download updates, so it never has one ready");
#endif
        Inst in = install(QStringLiteral("skip"));
        UpdateController::setLayoutForTests(in.layout);
        serve(QStringLiteral("/s"), in);
        uib::App app;
        app.start(m_dir.filePath(QStringLiteral("p-skip")));
        UpdateController *uc = UpdateController::of(app.mw);
        app.core->settings()->setValue(QString(keys::updates::Url), m_up->url(QStringLiteral("/s/latest")));
        UpdateController::s_offerHook = [&](const UpdateController::Offer &) { return int(UpdateController::SkipVersion); };
        QSignalSpy ready(uc, &UpdateController::updateReady);
        uc->scheduleStartCheck(0);
        QVERIFY(ready.wait(30000));
        QCOMPARE(app.core->settings()->s(keys::updates::SkipVersion), in.newVersion);
        QVERIFY(!UpdateController::hasPendingInstall());
        QVERIFY(!QFileInfo::exists(mx::upd::stageDirFor(in.prog, in.newVersion)));
        app.stop();
        QVERIFY(!UpdateController::finishOnExit());
        QVERIFY(mx::upd::verifyTree(in.prog, in.layout.manifest));
        clearHooks();
    }

    void settingsAboutAndBoxes()
    {
        // 4.2 profiles: "Check for a new version at start" off stays off
        const QString prof = m_dir.filePath(QStringLiteral("p-mig"));
        {
            uib::App app;
            app.start(prof);
            app.core->settings()->setValue(QString(keys::updates::CheckAtStart), false);
            app.core->settings()->setValue(QString(keys::updates::ModeMigrated), false);
            app.stop();
        }
        uib::App app;
        app.start(prof);
        QCOMPARE(app.core->settings()->s(keys::updates::Mode), QStringLiteral("off"));
        UpdateController *uc = UpdateController::of(app.mw);
        QCOMPARE(uc->mode(), QStringLiteral("off"));
#ifdef Q_OS_MACOS
        QCOMPARE(settingDefault(keys::updates::Mode).toString(), QStringLiteral("notify"));   // [mac-1]
#else
        QCOMPARE(settingDefault(keys::updates::Mode).toString(), QStringLiteral("auto"));
#endif
        // Settings > Miscellaneous > System Integration: four radios, each with a tool tip
        {
            SettingsDialog d(app.core, app.mw);
            QVERIFY(d.showPage(QStringLiteral("misc/system")));
#ifdef Q_OS_MACOS   // [mac-1] only what works on a Mac
            for (const char *m : {"auto", "ask"})
                QVERIFY2(!d.findChild<QRadioButton *>(QStringLiteral("set_updates_mode_") + QString::fromLatin1(m)), m);
            for (const char *m : {"notify", "off"}) {
#else
            for (const char *m : {"auto", "ask", "notify", "off"}) {
#endif
                auto *r = d.findChild<QRadioButton *>(QStringLiteral("set_updates_mode_") + QString::fromLatin1(m));
                QVERIFY2(r, m);
                QVERIFY2(!r->toolTip().isEmpty(), m);
                QCOMPARE(r->isChecked(), qstrcmp(m, "off") == 0);
            }
            QVERIFY(!d.findChild<QCheckBox *>(QStringLiteral("set_updates_checkAtStart")));
        }
        // the About box: version and what the last check found
        app.core->settings()->setValue(QString(keys::updates::LatestSeen), QString::fromLatin1(bumped(1)).mid(1));
        {
            AboutDialog about(app.core, app.mw);
            auto *l = about.findChild<QLabel *>(QStringLiteral("aboutUpdateStatus"));
            QVERIFY(l);
            QCOMPARE(l->text(), QStringLiteral("OctoMX %1 is available (you have %2).")
                                    .arg(displayVersion(QString::fromLatin1(bumped(1))), displayVersion(QStringLiteral(MX_VERSION_FULL))));
        }
        app.core->settings()->setValue(QString(keys::updates::LatestSeen), QStringLiteral(MX_VERSION_FULL));
        QCOMPARE(uc->statusLine(), QStringLiteral("OctoMX %1 is up to date.").arg(displayVersion(QStringLiteral(MX_VERSION_FULL))));
        // the real boxes: plain text, every button with a tool tip
        ReleaseInfo r;
        QVERIFY(parseLatestRelease(release(bumped(1).constData(), false, false, "<b>bold</b> notes"), &r));
        QStringList opened;
        UpdateController::s_openUrlHook = [&](const QString &u) { opened << u; };
        struct Want { const char *kind, *box; QStringList buttons; };
        const QList<Want> wants = {
            {"ask", "updateBox", {QStringLiteral("updateNow"), QStringLiteral("updateLater"), QStringLiteral("updateSkip")}},
            {"ready", "updateReadyBox", {QStringLiteral("updateRestart"), QStringLiteral("updateInstallLater"), QStringLiteral("updateSkip")}},
            {"progress", "updateProgressBox", {QStringLiteral("updateHide"), QStringLiteral("updateCancel")}},
            {"updated", "updatedBox", {QStringLiteral("updatedWhatsNew"), QStringLiteral("updatedOk")}},
        };
        for (const Want &w : wants) {
#ifdef Q_OS_MACOS
            if (qstrcmp(w.kind, "updated") != 0)
                continue;   // [mac-1] Update Now / ready / progress boxes do not exist on macOS (no install by itself)
#endif
            uc->showDemoBox(QString::fromLatin1(w.kind), r);
            QWidget *box = nullptr;
            QTRY_VERIFY((box = app.mw->findChild<QWidget *>(QString::fromLatin1(w.box))) && box->isVisible());
            for (const QString &b : w.buttons) {
                auto *pb = box->findChild<QAbstractButton *>(b);
                QVERIFY2(pb, qPrintable(b));
                QVERIFY2(!pb->toolTip().isEmpty(), qPrintable(b));
            }
            if (auto *t = box->findChild<QLabel *>(QStringLiteral("updateText")); t && qstrcmp(w.kind, "progress") != 0)
                QCOMPARE(t->textFormat(), Qt::PlainText);   // release notes are never interpreted as HTML
            if (qstrcmp(w.kind, "ask") == 0) {
                auto *link = box->findChild<QLabel *>(QStringLiteral("updateLink"));
                QVERIFY(link && !link->toolTip().isEmpty());
                emit link->linkActivated(QStringLiteral("page"));
                QCOMPARE(opened.size(), 1);
            }
            box->findChild<QAbstractButton *>(w.buttons.last())->click();
            QTRY_VERIFY(!app.mw->findChild<QWidget *>(QString::fromLatin1(w.box)) ||
                        !app.mw->findChild<QWidget *>(QString::fromLatin1(w.box))->isVisible());
        }
        QVERIFY(!UpdateController::hasPendingInstall());   // the pictures never install anything
        app.stop();
        clearHooks();
    }

    void cleanupTestCase()
    {
        delete m_srv;
        delete m_up;
#ifdef MX_UPDATE_TEST_HOOKS
        mx::upd::clearTestTrustedKeys();
#endif
    }
};

QTEST_MAIN(TstUpdate)
#include "tst_update.moc"

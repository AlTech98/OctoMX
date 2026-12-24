// SPDX-License-Identifier: GPL-3.0-or-later
// Smoke test: the main window on the frozen demo core, every page shown, a script exercising the
// driver verbs (search -> double-click -> download, menus, hotlist, float/dock, resize, shot).
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>

#include "mock/mock_core.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/legal_notice.h"
#include "ui/hotlist_pane.h"
#include "ui/kit/colors.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/pages/page.h"
#include "uib_helpers.h"   // [win-604] armMenu, waitMenu
#include "ui/pages/search_page.h"
#include "ui/script_driver.h"

using namespace mx;
using namespace mx::ui;

class TstSmoke : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    Core *m_core = nullptr;
    MainWindow *m_mw = nullptr;

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        MockOptions o;
        o.frozen = true;
        m_core = createMockCoreWithOptions(m_dir.filePath(QStringLiteral("profile")), o);
        Colors::instance()->attach(m_core->settings());
        m_core->start();
        m_mw = new MainWindow(m_core);
        m_mw->resize(1024, 689);
        m_mw->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_mw));
    }

    void titleAndPages()
    {
        QVERIFY(m_mw->windowTitle().startsWith(QStringLiteral("OctoMX v" MX_VERSION_STRING)));
        QVERIFY(m_mw->windowTitle().contains(QStringLiteral(" UL @ ")));          // demo uploads are running
        QVERIFY(m_mw->windowTitle().contains(QStringLiteral("  <Online")));
        for (const QString &id : MainWindow::pageIds()) {
            m_mw->showPage(id);
            QCOMPARE(m_mw->currentPageId(), id);
            QVERIFY(m_mw->page(id)->isVisible());
            QVERIFY(m_mw->pageButton(id)->isSelected());
            QTest::qWait(20);
        }
        m_mw->setHotlistVisible(true);
        QVERIFY(m_mw->pageButton(QStringLiteral("hotlist"))->isSelected());
        QVERIFY(m_mw->pageButton(MainWindow::pageIds().constLast())->isSelected());   // both selected at once
        m_mw->setHotlistVisible(false);
    }

    // [freeze-611] a tab change writes no setting: each write saved the settings file 500 ms later with two
    // fdatasyncs on the window's thread (a busy disk held the window after a tab change); the page is
    // stored when OctoMX closes (saveState, linksAndPersistence)
    void pageChangeWritesNoSetting()
    {
        QStringList written;
        const QMetaObject::Connection c = connect(m_core->settings(), &Settings::changed, this,
                                                  [&written](const QString &key, const QVariant &) { written << key; });
        const QStringList ids = MainWindow::pageIds();
        for (int round = 0; round < 2; ++round)
            for (const QString &id : ids) {
                m_mw->showPage(id);
                QCOMPARE(m_mw->currentPageId(), id);
                QCoreApplication::processEvents();
            }
        disconnect(c);
        QVERIFY2(!written.contains(QString(keys::ui::LastPage)), qPrintable(written.join(QLatin1Char(' '))));
        QVERIFY2(written.isEmpty(), qPrintable(QStringLiteral("written by tab changes: ") + written.join(QLatin1Char(' '))));
    }

    // [iss-6] a burst of upload reports (one for each peer a torrent uploads to) builds the title once,
    // not once for each report: with hundreds of peers that was most of the program's time
    void titleOncePerBurst()
    {
        QTRY_VERIFY(!m_core->transfers()->uploads().isEmpty());
        TransferInfo up = m_core->transfers()->uploads().first();
        QCoreApplication::processEvents();
        const int before = m_mw->titleUpdates();
        for (int i = 0; i < 300; ++i) {
            up.done = i;
            emit m_core->transfers()->transferChanged(up);
        }
        QCOMPARE(m_mw->titleUpdates(), before);   // nothing built while the reports arrive
        QTRY_VERIFY(m_mw->titleUpdates() > before);
        QVERIFY2(m_mw->titleUpdates() <= before + 2, qPrintable(QString::number(m_mw->titleUpdates() - before)));
        QVERIFY(m_mw->windowTitle().contains(QStringLiteral(" UL @ ")));
    }

    // the terms of use: asked once per profile, I Agree only after the check box, Exit refuses
    void termsOfUse()
    {
        Settings *st = m_mw->core()->settings();
        const QVariant before = st->value(QString(keys::internal::TermsAccepted));
        st->setValue(keys::internal::TermsAccepted, 0);
        QVERIFY(!LegalNotice::accepted(st));
        QCOMPARE(LegalNotice::paragraphs().size(), 6);
        QVERIFY(LegalNotice::paragraphs().first().contains(QStringLiteral("legal content")));
        // Exit: nothing is stored
        QTimer::singleShot(0, this, [] {
            auto *dlg = qobject_cast<LegalNotice *>(QApplication::activeModalWidget());
            QVERIFY(dlg);
            auto *agree = dlg->findChild<QPushButton *>(QStringLiteral("legalAgree"));
            QVERIFY(agree && !agree->isEnabled());
            // every paragraph is fully visible inside the dialog
            for (QWidget *w : dlg->findChildren<QWidget *>(QRegularExpression(QStringLiteral("^legal"))))
                QVERIFY2(dlg->rect().contains(w->geometry()), qPrintable(w->objectName()));
            if (!qEnvironmentVariableIsEmpty("MX_TERMS_SHOT"))   // for a look at the dialog
                dlg->grab().save(qEnvironmentVariable("MX_TERMS_SHOT"));
            dlg->findChild<QPushButton *>(QStringLiteral("legalExit"))->click();
        });
        QVERIFY(!LegalNotice::ensureAccepted(st));
        QVERIFY(!LegalNotice::accepted(st));
        // tick, I Agree: stored, and not asked again
        QTimer::singleShot(0, this, [] {
            auto *dlg = qobject_cast<LegalNotice *>(QApplication::activeModalWidget());
            QVERIFY(dlg);
            auto *agree = dlg->findChild<QPushButton *>(QStringLiteral("legalAgree"));
            dlg->findChild<QCheckBox *>(QStringLiteral("legalCheck"))->setChecked(true);
            QVERIFY(agree->isEnabled());
            agree->click();
        });
        QVERIFY(LegalNotice::ensureAccepted(st));
        QCOMPARE(st->i(keys::internal::TermsAccepted), qint64(LegalNotice::kTermsVersion));
        QVERIFY(LegalNotice::ensureAccepted(st));   // no dialog now (it would block here)
        // at every interface scale the texts and buttons stay inside the dialog, nothing overlaps
        for (double scale : {1.0, 1.5, 2.0, 3.0}) {
            setUiScale(scale);
            LegalNotice d(false);
            QList<QRect> boxes;
            for (QWidget *w : d.findChildren<QWidget *>(QRegularExpression(QStringLiteral("^legal")))) {
                QVERIFY2(d.rect().contains(w->geometry()), qPrintable(w->objectName()));
                for (const QRect &b : std::as_const(boxes))
                    QVERIFY2(!b.intersects(w->geometry()), qPrintable(w->objectName()));
                boxes << w->geometry();
            }
            QCOMPARE(boxes.size(), 6 + 3);   // six paragraphs, the check box, I Agree, Exit
            if (!qEnvironmentVariableIsEmpty("MX_TERMS_SHOT"))
                d.grab().save(qEnvironmentVariable("MX_TERMS_SHOT") + QStringLiteral(".%1.png").arg(int(scale * 100)));
        }
        setUiScale(1.0);
        // the read-only form of Help, Terms of Use...
        LegalNotice ro(true);
        QVERIFY(ro.findChild<QPushButton *>(QStringLiteral("legalClose")));
        QVERIFY(!ro.findChild<QPushButton *>(QStringLiteral("legalAgree")));
        st->setValue(keys::internal::TermsAccepted, before);
    }

    // [win-604] "arm-menu" before a context-menu line, "wait-menu <where>" after it: the open menu waited for (up to 5 s,
    // polled by the driver every 300 ms when it is not open at once), how long it took printed
    static bool menuVerbs(MainWindow *, const QString &verb, const QString &rest, const QStringList &, QString *error)
    {
        if (verb == QLatin1String("arm-menu")) {
            uib::armMenu();
            return true;
        }
        if (verb != QLatin1String("wait-menu"))
            return false;
        const QString where = rest.trimmed();
        auto ready = [where] {
            if (!uib::openMenu())
                return false;
            uib::waitMenu(qPrintable(QStringLiteral("scriptRun ") + where), 0);   // prints the time
            return true;
        };
        if (!ready()) {
            const uib::MenuWatch &w = uib::MenuWatch::get();
            qInfo("[menu] scriptRun %s: not open at once (shows %d, hides %d): waiting", qPrintable(where), w.shows, w.hides);
            ScriptDriver::current()->holdUntil(ready, 5000, QStringLiteral("the menu never opened in 5 s"));
        }
        Q_UNUSED(error);
        return true;
    }

    void scriptRun()
    {
        static const bool once = [] { ScriptDriver::addCommandHandler(&TstSmoke::menuVerbs); return true; }();
        Q_UNUSED(once);
        const QString shot = m_dir.filePath(QStringLiteral("smoke.png"));
        const int before = int(m_core->transfers()->downloads().size());
        ScriptDriver d(m_mw);
        d.setLines({
            QStringLiteral("page search"),
            QStringLiteral("type searchText velorine"),
            QStringLiteral("key searchText Return"),
            QStringLiteral("wait 400"),
            QStringLiteral("expect-rows searchResults 100"),
            QStringLiteral("expand-row searchResults 0"),
            QStringLiteral("select-row searchResults 1"),
            QStringLiteral("arm-menu"),   // [win-604] the menu waited for, not 50 ms
            QStringLiteral("context-menu searchResults 12"),
            QStringLiteral("wait-menu searchResults"),
            QStringLiteral("menu-pick Add To Hotlist"),
            QStringLiteral("wait 50"),
            QStringLiteral("dblclick-row searchResults 12"),
            QStringLiteral("wait 50"),
            QStringLiteral("page networks"),
            QStringLiteral("subtab other"),   // [maps-1] the name of 6.13: Overview
            QStringLiteral("context-menu networkList 1"),
            QStringLiteral("close-menus"),
            QStringLiteral("subtab ed2k"),
            QStringLiteral("context-menu serverList_ed2k 1"),
            QStringLiteral("close-menus"),
            QStringLiteral("hotlist on"),
            QStringLiteral("page transfers"),
            QStringLiteral("arm-menu"),
            QStringLiteral("context-menu downloadList 0"),
            QStringLiteral("wait-menu downloadList"),
            QStringLiteral("menu-pick Pause"),
            QStringLiteral("hotlist off"),
            QStringLiteral("float transfers"),
            QStringLiteral("wait 50"),
            QStringLiteral("dock transfers"),
            QStringLiteral("resize 800 600"),
            QStringLiteral("shot ") + shot,
            QStringLiteral("quit"),
        });
        QSignalSpy done(&d, &ScriptDriver::finished);
        d.start(0);
        QVERIFY(done.wait(20000));
        QCOMPARE(done.first().first().toInt(), 0);
        QVERIFY2(d.errors().isEmpty(), qPrintable(d.errors().join(QLatin1Char('\n'))));
        QVERIFY(QFileInfo(shot).size() > 1000);
        QCOMPARE(int(m_core->transfers()->downloads().size()), before + 1);   // the double-click started a download
        bool paused = false;
        for (const TransferInfo &t : m_core->transfers()->downloads())
            paused |= t.state == TransferState::Paused && t.id == QStringLiteral("d1");
        QVERIFY(paused);
        QVERIFY(m_mw->size() == QSize(800, 600));
        QVERIFY(!m_mw->isFloating(QStringLiteral("transfers")));
    }

    void badCommandFails()
    {
        ScriptDriver d(m_mw);
        d.setLines({QStringLiteral("frobnicate 1")});
        QSignalSpy done(&d, &ScriptDriver::finished);
        d.start(0);
        QVERIFY(done.wait(5000));
        QCOMPARE(done.first().first().toInt(), 2);
    }

    void linksAndPersistence()
    {
        const int before = int(m_core->transfers()->downloads().size());
        m_mw->addLinks({QStringLiteral("magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567&dn=Sintel"),
                        QStringLiteral("not a link")});
        QCOMPARE(int(m_core->transfers()->downloads().size()), before + 1);
        QCOMPARE(m_mw->currentPageId(), QStringLiteral("transfers"));
        m_mw->saveState();
        QVERIFY(!m_core->settings()->value(QStringLiteral("ui/geometry")).toByteArray().isEmpty());
        QCOMPARE(m_core->settings()->s(QStringLiteral("ui/lastPage")), QStringLiteral("transfers"));
    }

    void cleanupTestCase()
    {
        delete m_mw;
        QSignalSpy fin(m_core, &Core::shutdownFinished);
        m_core->shutdown();
        QVERIFY(fin.wait(5000));
        delete m_core;
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstSmoke t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_smoke.moc"

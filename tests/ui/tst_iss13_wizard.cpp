// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-13] Every page of the Setup Wizard at 100 and 125 %: its title is OctoMX's own rich text (a sized bold span),
// every other text plain. MX_ISS13_SHOTS=<dir>: a picture of every page (compared against main, where this test
// builds unchanged).
#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLabel>
#include <QtWidgets/QRadioButton>
#include <QtWidgets/QWizard>

#include "mock/mock_core.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/setup_wizard.h"
#include "ui/kit/colors.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme.h"

using namespace mx;
using namespace mx::ui;

class TstIss13Wizard : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    Core *m_core = nullptr;

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        MockOptions o;
        o.frozen = true;
        m_core = createMockCoreWithOptions(m_dir.filePath(QStringLiteral("profile")), o);
        Colors::instance()->attach(m_core->settings());
        // the same folder in every run (the pictures are compared); nothing is written, the wizard is cancelled
        m_core->settings()->setValue(keys::transfers::IncomingDir, QStringLiteral("/srv/octomx-test/Incoming"));
        m_core->start();
    }
    void cleanupTestCase()
    {
        m_core->shutdown();
        delete m_core;
        Colors::instance()->attach(nullptr);
    }

    void everyPage()
    {
        const QString shots = qEnvironmentVariable("MX_ISS13_SHOTS");
        const double was = uiScale();
        int pages = 0;
        for (const double f : {1.0, 1.25}) {
            setUiScale(f);
            installClassicLook(qApp);
            SetupWizard w(m_core);
            w.show();
            QVERIFY(QTest::qWaitForWindowExposed(&w));
            if (auto *custom = w.findChild<QRadioButton *>(QStringLiteral("wizCustom")))
                custom->setChecked(true);   // every page, one at a time
            QSet<int> seen;
            while (!seen.contains(w.currentId()) && w.currentId() >= 0) {
                seen.insert(w.currentId());
                QCoreApplication::processEvents();
                QTest::qWait(50);
                // the title label shows the page title as rich text, every other label of the page is plain
                for (QLabel *l : w.findChildren<QLabel *>())
                    if (l->isVisible() && l->textFormat() == Qt::RichText)
                        QVERIFY2(l->text().startsWith(QLatin1String("<span style=\"font-size:")), qPrintable(l->text()));
                if (!shots.isEmpty()) {
                    QDir().mkpath(shots);
                    w.grab().save(QStringLiteral("%1/%2-wizard-%3.png").arg(shots, QString::number(qRound(f * 100)), QString::number(w.currentId())));
                }
                ++pages;
                w.next();
            }
            w.reject();
        }
        setUiScale(was);
        installClassicLook(qApp);
        qInfo("%d wizard pages", pages);
        QVERIFY(pages >= 10);
    }
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstIss13Wizard t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_iss13_wizard.moc"

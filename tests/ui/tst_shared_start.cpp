// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-64] The Shared Files counter at a start: the files hashed in an earlier session are the library from the first
// moment ("N files shared"), not "0 files shared" until the library tells its first change. The program makes its
// window before the core starts (src/app/main.cpp) and shows it after: the same order here, with the real core and
// library on a real folder, and nothing of it read again.
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include "core/library.h"
#include "core/real_core.h"
#include "mx/services.h"
#include "mx/settings_keys.h"
#include "ui/kit/colors.h"
#include "ui/kit/status_bar.h"
#include "ui/main_window.h"

using namespace mx;
using namespace mx::ui;

class TstSharedStart : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;

    QString profile() const { return m_dir.filePath(QStringLiteral("profile")); }
    QString share() const { return m_dir.filePath(QStringLiteral("share")); }
    RealCore *makeCore()
    {
        auto *core = static_cast<RealCore *>(createRealCore(profile(), {}));
        Settings *s = core->settings();
        s->setValue(keys::transfers::IncomingDir, share());   // shared as finished downloads are
        s->setValue(keys::transfers::ShareCompleted, true);
        s->setValue(keys::transfers::IncompleteDir, m_dir.filePath(QStringLiteral("incomplete")));
        s->setValue(keys::transfers::MinFreeSpaceMB, 0);
        Colors::instance()->attach(s);
        return core;
    }
    static void down(RealCore *core)
    {
        core->shutdown();
        delete core;
        Colors::instance()->attach(nullptr);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        for (int i = 0; i < 40; ++i) {
            QDir().mkpath(share() + QStringLiteral("/Album %1").arg(i / 10));
            QFile f(share() + QStringLiteral("/Album %1/Track %2.mp3").arg(i / 10).arg(i));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray(20000 + i, char('a' + i % 26)));
        }
        // the first session: every file hashed and stored, then a clean quit
        RealCore *core = makeCore();
        core->start();
        QVERIFY(QTest::qWaitFor([core] {
            const QList<SharedFile> files = core->library()->files();
            return files.size() == 40 && std::all_of(files.cbegin(), files.cend(), [](const SharedFile &f) { return f.hashed; });
        }, 60000));
        down(core);
    }

    void counterFromTheFirstPaint()
    {
        RealCore *core = makeCore();
        auto *lib = qobject_cast<Library *>(core->library());
        QVERIFY(lib);
        auto *mw = new MainWindow(core);   // as the program: the window first (its pages read the library now: empty)
        mw->resize(1024, 689);
        mw->showPage(QStringLiteral("shared"));
        const int runs = lib->hashRuns();
        core->start();                     // the stored files are the library from here on
        mw->show();                        // no event handled between: what the first paint shows
        const QString first = mw->statusBar()->text();
        qInfo("status at the first paint: %s (library: %d files)", qPrintable(first), lib->fileCount());
        QCOMPARE(lib->fileCount(), 40);
        QVERIFY2(first.startsWith(QStringLiteral("40 files shared")), qPrintable(first));
        QVERIFY(QTest::qWaitForWindowExposed(mw));
        QVERIFY(lib->waitIdle(30000));
        QTest::qWait(800);   // the library's first push and the page's reload
        QVERIFY2(mw->statusBar()->text().startsWith(QStringLiteral("40 files shared")), qPrintable(mw->statusBar()->text()));
        QCOMPARE(lib->hashRuns() - runs, 0);   // nothing read again
        delete mw;
        down(core);
    }
};

QTEST_MAIN(TstSharedStart)
#include "tst_shared_start.moc"

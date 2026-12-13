// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] Transfers, "Rename..." (issue #43): the menu entry and F2, the dialog (names it refuses or
// repairs, tool tips), the question when the name is taken, the Rename button of Select Files..., the
// magnet link of a renamed torrent. The demo core. MX_SHOTS=<folder> keeps pictures.
#include <QtTest/QtTest>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QTreeWidget>

#include "uib_helpers.h"
#include "ui/dialogs/rename_dialog.h"
#include "ui/kit/list_view.h"
#include "ui/script_driver.h"

using namespace mx;
using namespace mx::ui;

class TstIss12 : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;

    MxListView *list() { return m_app.mw->findChild<MxListView *>(QStringLiteral("downloadList")); }
    QModelIndex rowOf(const QString &text)
    {
        MxListView *l = list();
        for (int i = 0; i < l->visibleRowCount(); ++i) {
            const QModelIndex v = l->visibleRow(i);
            if (!v.parent().isValid() && v.data().toString().contains(text)) return v;
        }
        return {};
    }
    QMenu *menuOf(const QString &text)
    {
        MxListView *l = list();
        const QModelIndex v = rowOf(text);
        if (!v.isValid()) return nullptr;
        l->clearSelection();
        l->selectRow(v);
        emit l->contextMenuAt(v, l->viewport()->mapToGlobal(QPoint(30, 30)));
        return uib::openMenu();
    }
    static void shot(QWidget *w, const QString &name)
    {
        const QString dir = qEnvironmentVariable("MX_SHOTS");
        if (!dir.isEmpty()) w->grab().save(dir + QLatin1Char('/') + name + QStringLiteral(".png"));
    }
    void shotWindow(const QString &name)
    {
        const QString dir = qEnvironmentVariable("MX_SHOTS");
        if (!dir.isEmpty()) ScriptDriver::shot(m_app.mw, dir + QLatin1Char('/') + name + QStringLiteral(".png"));
    }
    static void everythingHasATip(QWidget *d)
    {
        for (QWidget *w : d->findChildren<QWidget *>())
            if (!w->isHidden() && !w->objectName().isEmpty() && !w->objectName().startsWith(QLatin1String("qt_"))
                && (qobject_cast<QAbstractButton *>(w) || qobject_cast<QLineEdit *>(w) || qobject_cast<QComboBox *>(w)))
                QVERIFY2(!w->toolTip().isEmpty(), qPrintable(w->objectName()));
    }
    TransferInfo info(const QString &id) { return m_app.core->transfers()->transfer(id); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_app.start(m_dir.filePath(QStringLiteral("p")));
        m_app.mw->showPage(QStringLiteral("transfers"));
        QTest::qWait(30);
    }
    void cleanupTestCase()
    {
        RenameDialog::s_execHook = {};
        rename::s_takenHook = {};
        m_app.stop();
    }
    void cleanup()
    {
        RenameDialog::s_execHook = {};
        rename::s_takenHook = {};
        uib::closeMenus();
    }

    void menuEntry()
    {
        QMenu *m = menuOf(QStringLiteral("debian-13"));
        QVERIFY(m);
        auto *a = m->findChild<QAction *>(QStringLiteral("actRename"));
        QVERIFY(a);
        QVERIFY(a->isEnabled());
        QVERIFY(!a->toolTip().isEmpty());
        QCOMPARE(a->text(), QStringLiteral("Rename..."));
        QCOMPARE(a->shortcut(), QKeySequence(Qt::Key_F2));
        m->setActiveAction(a);
        shotWindow(QStringLiteral("iss12-menu"));
        uib::closeMenus();
        // several selected: one at a time
        MxListView *l = list();
        l->selectionModel()->select(rowOf(QStringLiteral("debian-13")), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        l->selectionModel()->select(rowOf(QStringLiteral("Sintel")), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        emit l->contextMenuAt(rowOf(QStringLiteral("Sintel")), l->viewport()->mapToGlobal(QPoint(30, 30)));
        m = uib::openMenu();
        QVERIFY(m);
        a = m->findChild<QAction *>(QStringLiteral("actRename"));
        QVERIFY(a && !a->isEnabled() && !a->toolTip().isEmpty());
    }

    void dialogChecksNames()
    {
        const QString id = QStringLiteral("d3");
        const QString old = info(id).name;
        int runs = 0;
        RenameDialog::s_execHook = [&](RenameDialog *d) {
            ++runs;
            d->show();
            everythingHasATip(d);
            auto *ok = d->findChild<QAbstractButton *>(QStringLiteral("renameOk"));
            auto *hint = d->findChild<QLabel *>(QStringLiteral("renameHint"));
            if (!ok || !hint) return int(QDialog::Rejected);
            // the name it has: nothing to do
            if (ok->isEnabled()) return int(QDialog::Rejected);
            d->edit()->setText(QStringLiteral("folder/name.iso"));
            if (ok->isEnabled() || hint->text().isEmpty()) return int(QDialog::Rejected);
            d->edit()->setText(QStringLiteral(".."));
            if (ok->isEnabled()) return int(QDialog::Rejected);
            d->edit()->setText(QStringLiteral("   "));
            if (ok->isEnabled()) return int(QDialog::Rejected);
            d->edit()->setText(QStringLiteral("CON"));
            if (!ok->isEnabled() || !hint->text().contains(QLatin1String("CON_"))) return int(QDialog::Rejected);
            d->edit()->setText(QStringLiteral("Debian: the DVD?.iso"));
            if (!ok->isEnabled() || !hint->text().contains(QLatin1String("Debian_ the DVD_.iso"))) return int(QDialog::Rejected);
            shot(d, QStringLiteral("iss12-dialog-repair"));
            d->edit()->setText(QStringLiteral("Debian DVD one.iso"));
            if (!ok->isEnabled()) return int(QDialog::Rejected);
            shot(d, QStringLiteral("iss12-dialog"));
            return int(QDialog::Accepted);
        };
        QMenu *m = menuOf(QStringLiteral("debian-13"));
        QVERIFY(m);
        m->findChild<QAction *>(QStringLiteral("actRename"))->trigger();
        uib::closeMenus();
        QCOMPARE(runs, 1);
        QVERIFY(QTest::qWaitFor([&] { return info(id).name == QLatin1String("Debian DVD one.iso"); }, 3000));
        QCOMPARE(info(id).originalName, old);
        QVERIFY(QTest::qWaitFor([&] { return rowOf(QStringLiteral("Debian DVD one.iso")).isValid(); }, 5000));
        // the magnet link keeps the torrent's own name
        m = menuOf(QStringLiteral("Debian DVD one"));
        QVERIFY(m);
        QAction *cm = uib::menuAction(m, QStringLiteral("Copy Magnet Link"));
        QVERIFY(cm && cm->isEnabled());
        cm->trigger();
        uib::closeMenus();
        const QString magnet = QGuiApplication::clipboard()->text();
        QVERIFY2(magnet.contains(QLatin1String("debian-13.2.0-amd64-DVD-1.iso")), qPrintable(magnet));
        QVERIFY(!magnet.contains(QLatin1String("Debian%20DVD")));
    }

    // [iss-12] review 2, point 8: a name of the form of our working files is refused, except the item's own
    void ownNameAllowed()
    {
        RenameDialog d({RenameDialog::Choice{QStringLiteral("Show.bin"), QString(), QStringLiteral("Show.bin"), QString()}},
                       QStringLiteral("Show.part"), QString());
        d.show();
        auto *ok = d.findChild<QAbstractButton *>(QStringLiteral("renameOk"));
        auto *hint = d.findChild<QLabel *>(QStringLiteral("renameHint"));
        QVERIFY(ok && hint);
        d.edit()->setText(QStringLiteral("Other.part"));
        QVERIFY(!ok->isEnabled());
        QVERIFY(hint->text().contains(QLatin1String("working files")));
        d.edit()->setText(QStringLiteral("Show.part"));
        QVERIFY2(ok->isEnabled(), qPrintable(hint->text()));
        QCOMPARE(d.newName(), QStringLiteral("Show.part"));
    }

    void f2()
    {
        int runs = 0;
        QString shown;
        RenameDialog::s_execHook = [&](RenameDialog *d) {
            ++runs;
            shown = d->edit()->text();
            return int(QDialog::Rejected);
        };
        MxListView *l = list();
        l->clearSelection();
        l->selectRow(rowOf(QStringLiteral("Sintel")));
        l->setFocus();
        QTest::keyClick(l, Qt::Key_F2);
        QCOMPARE(runs, 1);
        QCOMPARE(shown, QStringLiteral("Sintel.2010.720p.mkv"));
        QCOMPARE(info(QStringLiteral("d6")).name, QStringLiteral("Sintel.2010.720p.mkv"));   // cancelled: unchanged
        // nothing selected: nothing happens
        l->clearSelection();
        QTest::keyClick(l, Qt::Key_F2);
        QCOMPARE(runs, 1);
    }

    void takenNameAsks()
    {
        // a download whose file is on the disk, next to a file of the name the user types
        const QString dir = m_dir.filePath(QStringLiteral("files"));
        QDir().mkpath(dir);
        TransferInfo t = info(QStringLiteral("d6"));
        t.savePath = dir + QLatin1Char('/') + t.name;
        for (const QString &f : {t.name, QStringLiteral("Taken.mkv")}) {
            QFile x(dir + QLatin1Char('/') + f);
            QVERIFY(x.open(QIODevice::WriteOnly));
            x.write("x");
        }
        QString asked, offered;
        RenameDialog::s_execHook = [](RenameDialog *d) {
            d->edit()->setText(QStringLiteral("Taken.mkv"));
            return int(QDialog::Accepted);
        };
        rename::s_takenHook = [&](QWidget *, const QString &name, const QString &free) {
            asked = name;
            offered = free;
            return true;
        };
        QVERIFY(rename::renameDownload(m_app.mw, m_app.core, t));
        QCOMPARE(asked, QStringLiteral("Taken.mkv"));
        QCOMPARE(offered, QStringLiteral("Taken (2).mkv"));
        QVERIFY(QTest::qWaitFor([&] { return info(QStringLiteral("d6")).name == QLatin1String("Taken (2).mkv"); }, 3000));
    }

    void selectFilesRename()
    {
        const QString id = QStringLiteral("d8");
        bool checked = false;
        RenameDialog::s_execHook = [](RenameDialog *d) {
            d->edit()->setText(QStringLiteral("ED_HD (copy).avi"));
            return int(QDialog::Accepted);
        };
        QTimer::singleShot(200, this, [&] {
            QDialog *dlg = nullptr;
            (void)QTest::qWaitFor([&] { return (dlg = m_app.mw->findChild<QDialog *>(QStringLiteral("bundleFilesDialog"))) && dlg->isVisible(); }, 5000);
            if (!dlg) return;
            auto *b = dlg->findChild<QAbstractButton *>(QStringLiteral("bundleRename"));
            auto *tree = dlg->findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
            if (b && tree && !b->toolTip().isEmpty()) {
                QTreeWidgetItem *it = nullptr;
                for (int i = 0; i < tree->topLevelItemCount(); ++i)
                    if (tree->topLevelItem(i)->text(0) == QLatin1String("ED_HD.avi")) it = tree->topLevelItem(i);
                if (it) {
                    tree->setCurrentItem(it);
                    if (b->isEnabled()) {
                        b->click();
                        checked = QTest::qWaitFor([&] { return it->text(0) == QLatin1String("ED_HD (copy).avi"); }, 3000);
                        shot(dlg, QStringLiteral("iss12-select-files"));
                    }
                }
            }
            dlg->reject();
        });
        QMenu *m = menuOf(QStringLiteral("Elephants Dream"));
        QVERIFY(m);
        QAction *sf = uib::menuAction(m, QStringLiteral("Select Files..."));
        QVERIFY(sf);
        sf->trigger();
        uib::closeMenus();
        QVERIFY(QTest::qWaitFor([&] { return checked; }, 8000));
        bool found = false;
        for (const BundleFile &f : info(id).files)
            found = found || f.path == QLatin1String("ED_HD (copy).avi");
        QVERIFY(found);
        QCOMPARE(info(id).name, QStringLiteral("Elephants Dream (all formats)"));   // the download keeps its name
    }

    void scriptVerb()
    {
        ScriptDriver drv(m_app.mw);
        drv.setStopOnError(false);
        drv.setLines({QStringLiteral("rename d9 Rabbit Hole.mp3"), QStringLiteral("rename d9 bad/name.mp3")});
        QSignalSpy done(&drv, &ScriptDriver::finished);
        drv.start(0);
        QVERIFY(done.wait(10000));
        QVERIFY(QTest::qWaitFor([&] { return info(QStringLiteral("d9")).name == QLatin1String("Rabbit Hole.mp3"); }, 3000));
        QCOMPARE(drv.errors().size(), 1);   // the second line: refused
        QVERIFY2(drv.errors().first().contains(QLatin1String("rename refused")), qPrintable(drv.errors().first()));
    }
};

QTEST_MAIN(TstIss12)
#include "tst_iss12.moc"

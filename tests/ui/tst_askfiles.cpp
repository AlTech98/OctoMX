// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-files] The window "Select Files To Download" for a torrent of several files whose list came and which waits for
// the user's choice (TransferService::filesToChoose, ui/file_choice.cpp), and its tools (folders, filter, Select All /
// None on the files shown, sort, "here already", the setting's tick box). The demo core; the engine's side is
// tests/engine/tst_engine_askfiles.cpp. Invented names.
//   treeAndTools             folders tick their files, the bundle's own folder is no row, filter + Select None, sort
//                            by size, {-1} = nothing ticked, an empty list is never "every file", setFiles when shown,
//                            here already, the free line
//   bigListOpensQuickly      20,000 files in 200 folders
//   opensByItselfNotModal    the window opens without being asked, is not modal, OK gives the choice
//   severalOneAfterAnother   three torrents: one window at a time, in their order; Cancel leaves the row waiting
//   reopenFromTheRow         a double click on a waiting row and Select Files... open it again
//   noFocusWhileTyping       a text field of OctoMX has the focus: the window is shown without taking it
//   trayThenBack             main window in the tray: no window, the tray message; back: the window opens
//   tickBoxIsTheSetting      "Ask this for every torrent of several files" is transfers/askTorrentFiles
//   waitingIsNotRunning      the exit question does not count a waiting row
//   openedAgainShowsTheRow   [mine-614] the torrent opened again while its row is in the list: its present choice
//                            ticked, its complete file marked, the line that says so; Cancel and OK unchanged change
//                            nothing
#include <QtCore/QElapsedTimer>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QTreeWidget>

#include "uib_helpers.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/file_choice.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/translation.h"
#include "ui/main_window.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/transfers_page.h"
#include "ui/os_integration.h"
#include "ui/tray.h"

using namespace mx;
using namespace mx::ui;

namespace {

QList<BundleFile> sampleFiles()
{
    // a root folder (the torrent's), a sub folder with two files, one file beside it
    const QStringList paths{QStringLiteral("Sample Pack/Clips/Clip A.bin"), QStringLiteral("Sample Pack/Clips/Clip B.bin"),
                            QStringLiteral("Sample Pack/Notes.txt"), QStringLiteral("Sample Pack/.pad/123")};
    const QList<qint64> sizes{3000, 9000, 500, 77};
    QList<BundleFile> out;
    for (int i = 0; i < paths.size(); ++i) {
        BundleFile f;
        f.path = paths[i];
        f.size = sizes[i];
        f.index = i;
        out << f;
    }
    return out;
}

TransferInfo waitingRow(const QString &id, const QString &name)
{
    TransferInfo t;
    t.id = id;
    t.name = name;
    t.isBundle = true;
    t.state = TransferState::Queued;
    t.statusText = MX_TT("Waiting: choose its files");
    t.chooseFiles = 2;
    t.networks << Net::BitTorrent;
    for (int i = 0; i < 3; ++i) {
        BundleFile f;
        f.path = name + QStringLiteral("/Part %1.bin").arg(i + 1);
        f.size = 1000000 * (i + 1);
        f.index = i;
        t.files << f;
        t.size += f.size;
    }
    return t;
}

QTreeWidgetItem *itemNamed(QTreeWidget *tree, const QString &text)
{
    const QList<QTreeWidgetItem *> l = tree->findItems(text, Qt::MatchExactly | Qt::MatchRecursive);
    return l.isEmpty() ? nullptr : l.first();
}

} // namespace

class TstAskFiles : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    QStringList m_notices;

    BundleFilesDialog *shown(int ms = 3000)
    {
        BundleFilesDialog *d = nullptr;
        (void)QTest::qWaitFor([&] {
            FileChoice *fc = FileChoice::of(m_app.mw);
            d = fc ? fc->window() : nullptr;
            return d && d->isVisible();
        }, ms);
        return d && d->isVisible() ? d : nullptr;
    }
    TransferInfo row(const QString &id) { return m_app.core->transfers()->transfer(id); }
    void ask(const QString &id) { emit m_app.core->transfers()->filesToChoose(id, {}); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        const bool pictures = qEnvironmentVariableIsSet("MX_ASKFILES_SHOTS");
        qputenv("MX_FREE_SPACE_BYTES", pictures ? "149250000000" : "5000");   // the free space of the target disk
        if (pictures && qEnvironmentVariableIsSet("MX_ASKFILES_LANG"))   // pictures in another language
            translation::setForcedLanguage(qEnvironmentVariable("MX_ASKFILES_LANG"));
        m_app.start(m_dir.path() + QStringLiteral("/p"));
        if (pictures)
            translation::follow(m_app.core->settings());
        FileChoice::s_noticeHook = [this](const QString &title, const QString &body) { m_notices << title + QLatin1Char('|') + body; };
        QVERIFY(FileChoice::of(m_app.mw));
    }
    void cleanupTestCase()
    {
        FileChoice::s_noticeHook = nullptr;
        m_app.stop();
    }
    void cleanup()
    {
        uib::closeMenus();
        if (FileChoice *fc = FileChoice::of(m_app.mw))
            while (BundleFilesDialog *d = fc->window()) {
                d->reject();
                QTest::qWait(20);
            }
    }

    // pictures for the owner: the waiting row and the window, 100 and 150 % (MX_ASKFILES_SHOTS=<folder>,
    // MX_ASKFILES_LANG=de); invented names
    void pictures()
    {
        const QString dir = qEnvironmentVariable("MX_ASKFILES_SHOTS");
        if (dir.isEmpty())
            QSKIP("MX_ASKFILES_SHOTS not set");
        QDir().mkpath(dir);
        const QString lang = qEnvironmentVariable("MX_ASKFILES_LANG", QStringLiteral("en"));
        TransferInfo t = waitingRow(QStringLiteral("ask-pic"), QStringLiteral("Sample Nature Films Collection"));
        t.files.clear();
        t.size = 0;
        const QStringList paths{QStringLiteral("Season 1/Episode 01 Forest.mkv"), QStringLiteral("Season 1/Episode 02 River.mkv"),
                                QStringLiteral("Season 1/Episode 03 Mountains.mkv"), QStringLiteral("Season 2/Episode 01 Desert.mkv"),
                                QStringLiteral("Season 2/Episode 02 Coast.mkv"), QStringLiteral("Extras/Making Of.mkv"),
                                QStringLiteral("Extras/Subtitles/English.srt"), QStringLiteral("Read Me.txt")};
        const QList<qint64> sizes{4100000000, 3950000000, 4230000000, 3870000000, 4020000000, 1650000000, 48000, 2100};
        for (int i = 0; i < paths.size(); ++i) {
            t.files << BundleFile{QStringLiteral("Sample Nature Films Collection/") + paths[i], sizes[i], i};
            t.size += sizes[i];
        }
        t.savePath = m_dir.path() + QStringLiteral("/incoming/Sample Nature Films Collection");
        mockInsertDownload(m_app.core, t);
        for (double scale : {1.0, 1.5}) {
            setUiScale(scale);
            const QString tag = QStringLiteral("%1-%2").arg(lang).arg(int(scale * 100));
            MainWindow mw(m_app.core);
            mw.resize(S(1000), S(640));
            mw.show();
            QVERIFY(QTest::qWaitForWindowExposed(&mw));
            mw.showPage(QStringLiteral("transfers"));
            QTest::qWait(150);
            QVERIFY(mw.grab().save(QDir(dir).filePath(tag + QStringLiteral("-waiting-row.png"))));
            FileChoice *fc = FileChoice::of(&mw);
            QVERIFY(fc);
            fc->ask(QStringLiteral("ask-pic"), {}, true);
            BundleFilesDialog *d = nullptr;
            QVERIFY(QTest::qWaitFor([&] { return (d = fc->window()) && d->isVisible(); }, 3000));
            QTest::qWait(150);
            QVERIFY(d->grab().save(QDir(dir).filePath(tag + QStringLiteral("-window.png"))));
            auto *tree = d->findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
            itemNamed(tree, QStringLiteral("Extras"))->setCheckState(0, Qt::Unchecked);
            d->findChild<QLineEdit *>(QStringLiteral("bundleFilter"))->setText(QStringLiteral("episode 0"));
            QTest::qWait(80);
            QVERIFY(d->grab().save(QDir(dir).filePath(tag + QStringLiteral("-window-filter.png"))));
            d->reject();
            QTest::qWait(50);
        }
        setUiScale(1.0);
    }

    void treeAndTools()
    {
        BundleFilesDialog d(QStringLiteral("Sample Pack"), sampleFiles(), {});
        d.show();
        auto *tree = d.findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
        auto *ok = d.findChild<QPushButton *>(QStringLiteral("bundleOk"));
        auto *all = d.findChild<QPushButton *>(QStringLiteral("bundleSelectAll"));
        auto *none = d.findChild<QPushButton *>(QStringLiteral("bundleSelectNone"));
        auto *filter = d.findChild<QLineEdit *>(QStringLiteral("bundleFilter"));
        auto *total = d.findChild<QLabel *>(QStringLiteral("bundleTotal"));
        QVERIFY(tree && ok && all && none && filter && total);
        QVERIFY(!filter->toolTip().isEmpty() && !tree->header()->toolTip().isEmpty());
        // the torrent's folder is no row; the pad file is not shown
        QCOMPARE(tree->topLevelItemCount(), 2);
        QTreeWidgetItem *clips = itemNamed(tree, QStringLiteral("Clips"));
        QVERIFY(clips && !clips->parent() && clips->childCount() == 2);
        QVERIFY(itemNamed(tree, QStringLiteral("Notes.txt")));
        QVERIFY(!itemNamed(tree, QStringLiteral("123")));
        QCOMPARE(d.selectedIndexes(), QList<int>());
        QVERIFY(total->text().startsWith(QStringLiteral("3 of 3 files selected")));
        // a folder unticks its files
        clips->setCheckState(0, Qt::Unchecked);
        QCOMPARE(d.selectedIndexes(), QList<int>({2}));
        QVERIFY(ok->isEnabled());
        clips->child(1)->setCheckState(0, Qt::Checked);
        QCOMPARE(clips->checkState(0), Qt::PartiallyChecked);
        QCOMPARE(d.selectedIndexes(), QList<int>({1, 2}));
        // the filter: Select None acts on the files shown only
        filter->setText(QStringLiteral("clip b"));
        QVERIFY(itemNamed(tree, QStringLiteral("Notes.txt"))->isHidden());
        none->click();
        QCOMPARE(d.selectedIndexes(), QList<int>({2}));
        all->click();
        QCOMPARE(d.selectedIndexes(), QList<int>({1, 2}));
        filter->clear();
        QVERIFY(!itemNamed(tree, QStringLiteral("Notes.txt"))->isHidden());
        none->click();
        QVERIFY(!ok->isEnabled());
        QCOMPARE(d.selectedIndexes(), QList<int>({-1}));   // nothing is never "every file"
        all->click();
        // sort by size: largest first, then reversed
        tree->header()->sectionClicked(1);
        QCOMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("Clips"));
        QCOMPARE(clips->child(0)->text(0), QStringLiteral("Clip B.bin"));
        tree->header()->sectionClicked(1);
        QCOMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("Notes.txt"));
        QCOMPARE(d.selectedIndexes(), QList<int>());   // the order of the rows does not change the choice
        // {-1}: nothing ticked, OK waits
        d.setFiles(sampleFiles(), {-1});
        QVERIFY(!ok->isEnabled());
        QCOMPARE(d.selectedIndexes(), QList<int>({-1}));
        // an empty list (still fetched): OK waits, never "every file"
        d.setFiles({}, {});
        QVERIFY(!ok->isEnabled());
        QCOMPARE(d.selectedIndexes(), QList<int>({-1}));
        // set while shown, with a file here already: its bytes are not counted
        d.setFiles(sampleFiles(), {});
        QVERIFY(ok->isEnabled());
        d.setFilesHere({1});
        QCOMPARE(d.selectedIndexes(), QList<int>());
        QVERIFY2(total->text().startsWith(QStringLiteral("3 of 3 files selected, 3.42 KB to download")), qPrintable(total->text()));
        QVERIFY2(total->text().contains(QStringLiteral("here already")), qPrintable(total->text()));
        // the free space of the target disk (read in a thread): enough, then not enough
        d.setTargetFolder(m_dir.path() + QStringLiteral("/not/made/yet"));
        QTRY_VERIFY2(total->text().endsWith(QStringLiteral("; 4.88 KB free on the target disk")), qPrintable(total->text()));
        d.setFilesHere({});
        QVERIFY2(total->text().endsWith(QStringLiteral("; only 4.88 KB free on the target disk")), qPrintable(total->text()));
        // the free line for a caller's tick box: under the totals, above the buttons
        auto *box = new QCheckBox(QStringLiteral("Extra"));
        d.addExtraLine(box);
        QVERIFY(box->parent() == &d && box->isVisible());
        QVERIFY(box->geometry().top() >= total->geometry().bottom());
        QVERIFY(box->geometry().bottom() < ok->geometry().top());
        for (QWidget *w : d.findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly))
            if (w != box && w->isVisible())
                QVERIFY2(!w->geometry().intersects(box->geometry()), qPrintable(w->objectName()));
    }

    void bigListOpensQuickly()
    {
        QList<BundleFile> files;
        for (int i = 0; i < 20000; ++i)
            files << BundleFile{QStringLiteral("Big Pack/Folder %1/File %2.bin").arg(i / 100).arg(i), 1000 + i, i};
        QElapsedTimer t;
        t.start();
        BundleFilesDialog d(QStringLiteral("Big Pack"), files, {});
        d.show();
        QCoreApplication::processEvents();
        const qint64 open = t.elapsed();
        t.restart();
        d.findChild<QPushButton *>(QStringLiteral("bundleSelectNone"))->click();
        auto *tree = d.findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
        itemNamed(tree, QStringLiteral("Folder 7"))->setCheckState(0, Qt::Checked);
        QCoreApplication::processEvents();
        const qint64 tick = t.elapsed();
        qInfo("20,000 files: open %lld ms, Select None and one folder %lld ms", open, tick);
        QCOMPARE(d.selectedIndexes().size(), 100);
        QVERIFY2(open < 5000 && tick < 3000, "the window froze");
    }

    void opensByItselfNotModal()
    {
        mockInsertDownload(m_app.core, waitingRow(QStringLiteral("ask-a"), QStringLiteral("Sample Pack A")));
        ask(QStringLiteral("ask-a"));
        BundleFilesDialog *d = shown();
        QVERIFY(d);
        QVERIFY(!d->isModal());
        QCOMPARE(QApplication::activeModalWidget(), nullptr);
        QVERIFY(m_app.mw->isEnabled());
        auto *box = d->findChild<QCheckBox *>(QStringLiteral("bundleAskAlways"));
        QVERIFY(box && box->isVisible() && !box->toolTip().isEmpty());
        QCOMPARE(d->selectedIndexes(), QList<int>());
        auto *tree = d->findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
        itemNamed(tree, QStringLiteral("Part 2.bin"))->setCheckState(0, Qt::Unchecked);
        d->findChild<QPushButton *>(QStringLiteral("bundleOk"))->click();
        QTRY_COMPARE(row(QStringLiteral("ask-a")).chooseFiles, 0);
        const TransferInfo t = row(QStringLiteral("ask-a"));
        QVERIFY(t.files[0].wanted && !t.files[1].wanted && t.files[2].wanted);
    }

    void severalOneAfterAnother()
    {
        const QStringList ids{QStringLiteral("ask-b1"), QStringLiteral("ask-b2"), QStringLiteral("ask-b3")};
        for (int i = 0; i < 3; ++i) {
            mockInsertDownload(m_app.core, waitingRow(ids[i], QStringLiteral("Sample Pack B%1").arg(i + 1)));
            ask(ids[i]);
        }
        QStringList order;
        for (int i = 0; i < 3; ++i) {
            BundleFilesDialog *d = shown();
            QVERIFY(d);
            QCOMPARE(m_app.mw->findChildren<BundleFilesDialog *>().size(), 1);
            order << FileChoice::of(m_app.mw)->windowId();
            d->reject();   // Cancel: the row keeps waiting
            QTRY_VERIFY(FileChoice::of(m_app.mw)->windowId() != order.last());
        }
        QCOMPARE(order, ids);
        for (const QString &id : ids) {
            QCOMPARE(row(id).chooseFiles, 2);
            QCOMPARE(QString(row(id).statusText), QStringLiteral("Waiting: choose its files"));
        }
    }

    void reopenFromTheRow()
    {
        const QString id = QStringLiteral("ask-c");
        mockInsertDownload(m_app.core, waitingRow(id, QStringLiteral("Sample Pack C")));
        m_app.mw->showPage(QStringLiteral("transfers"));
        auto *tp = qobject_cast<TransfersPage *>(m_app.mw->page(QStringLiteral("transfers")));
        QVERIFY(tp);
        MxListView *l = tp->downloadList();
        auto *model = qobject_cast<TransferModel *>(l->model());
        QModelIndex src;
        for (int r = 0; model && r < model->rowCount(); ++r)
            if (model->transferAt(r).id == id)
                src = model->index(r, 0);
        QVERIFY(src.isValid());
        emit l->rowActivated(l->mapFromSource(src));   // a double click
        BundleFilesDialog *d = shown();
        QVERIFY(d);
        QCOMPARE(FileChoice::of(m_app.mw)->windowId(), id);
        d->reject();
        QTRY_VERIFY(!FileChoice::of(m_app.mw)->window());
        // Select Files... in its menu
        const QModelIndex v = l->mapFromSource(src);
        l->setCurrentIndex(v);
        l->selectionModel()->select(v, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        emit l->contextMenuAt(v, l->viewport()->mapToGlobal(l->visualRect(v).center()));
        QMenu *m = uib::openMenu();
        QVERIFY(m);
        QAction *sf = uib::menuAction(m, QStringLiteral("Select Files..."));
        QVERIFY(sf && sf->isEnabled());
        sf->trigger();
        d = shown();
        QVERIFY(d);
        QCOMPARE(FileChoice::of(m_app.mw)->windowId(), id);
        d->findChild<QPushButton *>(QStringLiteral("bundleOk"))->click();
        QTRY_COMPARE(row(id).chooseFiles, 0);
    }

    void noFocusWhileTyping()
    {
        const QString id = QStringLiteral("ask-d");
        mockInsertDownload(m_app.core, waitingRow(id, QStringLiteral("Sample Pack D")));
        m_app.mw->activateWindow();
        auto *field = new QLineEdit(m_app.mw);
        field->setObjectName(QStringLiteral("typingHere"));
        field->show();
        field->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), field);
        ask(id);
        BundleFilesDialog *d = shown();
        QVERIFY(d);
        QVERIFY(d->testAttribute(Qt::WA_ShowWithoutActivating));
        QTest::qWait(100);
        QCOMPARE(QApplication::focusWidget(), field);
        d->reject();
        QTRY_VERIFY(!FileChoice::of(m_app.mw)->window());
        // asked for by the user: it takes the focus
        FileChoice::of(m_app.mw)->ask(id, {}, true);
        d = shown();
        QVERIFY(d);
        QVERIFY(!d->testAttribute(Qt::WA_ShowWithoutActivating));
        d->reject();
        delete field;
    }

    void trayThenBack()
    {
        TrayController::setTrayAvailableOverride(1);
        TrayController *tray = TrayController::of(m_app.mw);
        QVERIFY(tray);
        tray->hideToTray();
        QTRY_VERIFY(tray->isHiddenToTray());
        const QString id = QStringLiteral("ask-e");
        mockInsertDownload(m_app.core, waitingRow(id, QStringLiteral("Sample Pack E")));
        m_notices.clear();
        ask(id);
        QTest::qWait(300);
        QVERIFY(!FileChoice::of(m_app.mw)->window());
        QCOMPARE(m_notices.size(), 1);
        QVERIFY2(m_notices[0].contains(QStringLiteral("Sample Pack E")), qPrintable(m_notices[0]));
        QCOMPARE(FileChoice::of(m_app.mw)->pending(), QStringList{id});
        tray->restore();
        BundleFilesDialog *d = shown();
        QVERIFY(d);
        QCOMPARE(FileChoice::of(m_app.mw)->windowId(), id);
        QCOMPARE(m_notices.size(), 1);
        d->reject();
        // minimised: the same
        m_app.mw->showMinimized();
        QTRY_VERIFY(m_app.mw->isMinimized());
        ask(id);
        QTest::qWait(300);
        QVERIFY(!FileChoice::of(m_app.mw)->window());
        QCOMPARE(m_notices.size(), 2);
        m_app.mw->showNormal();
        QVERIFY(shown());
        TrayController::setTrayAvailableOverride(-1);
    }

    void tickBoxIsTheSetting()
    {
        Settings *st = m_app.core->settings();
        st->setValue(QString(keys::transfers::AskTorrentFiles), true);
        const QString id = QStringLiteral("ask-f");
        mockInsertDownload(m_app.core, waitingRow(id, QStringLiteral("Sample Pack F")));
        ask(id);
        BundleFilesDialog *d = shown();
        QVERIFY(d);
        auto *box = d->findChild<QCheckBox *>(QStringLiteral("bundleAskAlways"));
        QVERIFY(box && box->isChecked());
        box->click();
        QCOMPARE(st->b(keys::transfers::AskTorrentFiles), false);
        box->click();
        QCOMPARE(st->b(keys::transfers::AskTorrentFiles), true);
        d->reject();
    }

    void waitingIsNotRunning()
    {
        TrayController *tray = TrayController::of(m_app.mw);
        const int before = tray->activeDownloads();
        mockInsertDownload(m_app.core, waitingRow(QStringLiteral("ask-g"), QStringLiteral("Sample Pack G")));
        QCOMPARE(tray->activeDownloads(), before);
        TransferInfo q = waitingRow(QStringLiteral("ask-h"), QStringLiteral("Sample Pack H"));
        q.chooseFiles = 0;
        mockInsertDownload(m_app.core, q);
        QCOMPARE(tray->activeDownloads(), before + 1);
    }

    void openedAgainShowsTheRow()
    {
        // a row of the torrent that got file 1 of 3 (complete); the same .torrent opened again in the window: the engine
        // proposes what the row wants now (tst_engine_askfiles widenAsks)
        const QString id = QStringLiteral("ask-i");
        TransferInfo t = waitingRow(id, QStringLiteral("Sample Pack I"));
        t.chooseFiles = 0;
        t.state = TransferState::Completed;
        t.statusText = MX_TT("Complete");
        for (BundleFile &f : t.files) {
            f.wanted = f.index == 0;
            f.done = f.wanted ? f.size : 0;
        }
        t.size = t.done = t.files[0].size;
        mockInsertDownload(m_app.core, t);
        auto wantedOf = [&] {
            QList<int> w;
            for (const BundleFile &f : row(id).files)
                if (f.wanted) w << f.index;
            return w;
        };
        for (const bool ok : {false, true}) {
            emit m_app.core->transfers()->filesToChoose(id, {0});
            BundleFilesDialog *d = shown();
            QVERIFY(d);
            QCOMPARE(FileChoice::of(m_app.mw)->windowId(), id);
            QCOMPARE(d->selectedIndexes(), QList<int>({0}));
            auto *line = d->findChild<QLabel *>(QStringLiteral("bundleInList"));
            QVERIFY(line && line->isVisible());
            QCOMPARE(line->text(), QStringLiteral("This torrent is in the list already: your choice changes its download."));
            auto *tree = d->findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
            QTreeWidgetItem *one = itemNamed(tree, QStringLiteral("Part 1.bin"));
            QVERIFY(one && one->font(0).italic() && one->toolTip(0).contains(QStringLiteral("here already")));
            QVERIFY(!itemNamed(tree, QStringLiteral("Part 2.bin"))->font(0).italic());
            if (ok) d->findChild<QPushButton *>(QStringLiteral("bundleOk"))->click();
            else d->reject();
            QTRY_VERIFY(!FileChoice::of(m_app.mw)->window());
            QCOMPARE(wantedOf(), QList<int>({0}));
            QCOMPARE(row(id).state, TransferState::Completed);
        }
        // a row that waits for its choice: no such line (it is the first choice of that row)
        mockInsertDownload(m_app.core, waitingRow(QStringLiteral("ask-j"), QStringLiteral("Sample Pack J")));
        ask(QStringLiteral("ask-j"));
        BundleFilesDialog *d = shown();
        QVERIFY(d);
        QVERIFY(!d->findChild<QLabel *>(QStringLiteral("bundleInList")));
    }
};

QTEST_MAIN(TstAskFiles)
#include "tst_askfiles.moc"

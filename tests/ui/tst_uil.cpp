// SPDX-License-Identifier: GPL-3.0-or-later
// [ui-l] The status line shows the totals of the session and the free space where there is room and never
// takes any from the page's own texts; "Download To" and the boxes in the dialogs give one download a folder
// of its own, checked before it starts, while a plain download goes to the incoming folder at once; the
// Transfers lists have five more columns, hidden until chosen, also for a layout stored without them.
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QMessageBox>

#include "uib_helpers.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/file_download_dialog.h"
#include "ui/dialogs/save_folder.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/kit/format.h"
#include "ui/kit/free_space.h"
#include "ui/kit/list_view.h"
#include "ui/kit/status_bar.h"
#include "ui/models/search_model.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/search_page.h"
#include "ui/pages/transfers_page.h"

using namespace mx;
using namespace mx::ui;

class TstUil : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    uib::App m_app;
    QStringList m_boxes;
    bool m_boxAnswer = false;
    QString m_chosen;

    TransfersPage *page() const { return qobject_cast<TransfersPage *>(m_app.mw->page(QStringLiteral("transfers"))); }
    SearchTab *searchTab() const { return qobject_cast<SearchPage *>(m_app.mw->page(QStringLiteral("search")))->currentTab(); }
    Settings *st() const { return m_app.core->settings(); }
    TransferService *ts() const { return m_app.core->transfers(); }
    QString folder(const char *name)
    {
        const QString d = m_dir.filePath(QString::fromLatin1(name));
        QDir().mkpath(d);
        return d;
    }
    QString folderOf(const QString &id) const { return QFileInfo(ts()->transfer(id).savePath).absolutePath(); }
    // a result that is one file, selected; -1 = none
    int selectFile(int from = 0)
    {
        SearchTab *t = searchTab();
        for (int r = from; r < t->model()->hitCount(); ++r) {
            const SearchHit h = t->model()->hitAt(r);
            if (h.isBundle || h.sources.isEmpty() || !h.fileName.endsWith(QLatin1String(".mp3")))
                continue;
            const QModelIndex vi = t->list()->mapFromSource(t->model()->index(r, 0));
            if (!vi.isValid())
                continue;
            t->list()->selectRow(vi);
            return r;
        }
        return -1;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        SearchTab::s_askHook = [](const QString &, const QString &) { return int(QMessageBox::Yes); };
        savefolder::s_chooseHook = [this](QWidget *) { return m_chosen; };
        savefolder::s_boxHook = [this](int, const QString &text) { m_boxes << text; return m_boxAnswer; };
        // a layout of the version with seven columns: Rate in front of Status, Time Left hidden, own widths
        QVariantMap old{{QStringLiteral("order"), QVariantList{0, 1, 2, 3, 5, 4, 6}}, {QStringLiteral("hidden"), QVariantList{6}},
                        {QStringLiteral("widths"), QVariantList{300, 150, 90, 100, 130, 70, 60}},
                        {QStringLiteral("fractions"), QVariantList{0.36, 0.18, 0.11, 0.12, 0.15, 0.08, -1.0}}};
        uib::App a;
        a.start(m_dir.filePath(QStringLiteral("p")));
        a.core->settings()->setValue(keys::ui::columnsKey(QStringLiteral("uploads")), old);
        a.core->settings()->sync();
        delete a.mw;   // without saving the layout it shows
        a.mw = nullptr;
        a.stop();
        m_app.start(m_dir.filePath(QStringLiteral("p")));
    }
    void cleanupTestCase()
    {
        m_app.stop();
        SearchTab::s_askHook = nullptr;
        savefolder::s_chooseHook = nullptr;
        savefolder::s_boxHook = nullptr;
    }

    // ------------------------------------------------------------------------------ #18 columns

    void hiddenUntilChosen()
    {
        m_app.mw->showPage(QStringLiteral("transfers"));
        for (MxListView *l : {page()->downloadList(), page()->uploadList()}) {
            QCOMPARE(l->header()->count(), 12);
            for (int c : transfers::trafficColumns())
                QVERIFY(l->header()->isSectionHidden(c));
            QVERIFY(l->columnsFillViewport());
        }
        // the old layout of the uploads is still the user's
        QHeaderView *h = page()->uploadList()->header();
        QCOMPARE(h->visualIndex(transfers::URate), 4);
        QVERIFY(h->isSectionHidden(transfers::UTimeLeft));
        QVERIFY(page()->uploadList()->hasUserLayout());
    }

    void chosenInTheHeaderMenuAndKept()
    {
        MxListView *l = page()->downloadList();
        QMenu *menu = l->columnMenu();
        for (const char *name : {"Down Speed", "Up Speed", "Uploaded (session)", "Uploaded (total)", "Ratio"}) {
            QAction *a = uib::menuAction(menu, QString::fromLatin1(name));
            QVERIFY2(a, name);
            QVERIFY2(a->toolTip() != a->text(), name);
            a->trigger();
        }
        menu->close();
        QVERIFY(l->columnsFillViewport());
        const TransferModel *m = page()->downloadModel();
        QTRY_VERIFY(!m->index(0, transfers::DRatio).data().toString().isEmpty());   // asked for once it is shown
        const FileTraffic v = ts()->fileTraffic().value(m->index(0, 0).data(IdRole).toString());
        QCOMPARE(m->index(0, transfers::DTotal).data().toString(), fmt::size(v.uploadedTotal));
        QCOMPARE(m->index(0, transfers::DSession).data().toString(), fmt::size(v.uploadedSession));
        QCOMPARE(m->index(0, transfers::DRatio).data().toString(),
                 QString::number(double(v.uploadedTotal) / double(v.size), 'f', 2).replace(QLatin1Char('.'), fmt::decimalPoint()));
        m_app.stop();
        m_app.start(m_dir.filePath(QStringLiteral("p")));
        m_app.mw->showPage(QStringLiteral("transfers"));
        for (int c : transfers::trafficColumns()) {
            QVERIFY(!page()->downloadList()->header()->isSectionHidden(c));
            QVERIFY(page()->uploadList()->header()->isSectionHidden(c));
        }
        page()->downloadList()->resetColumns();
        QVERIFY(page()->downloadList()->header()->isSectionHidden(transfers::DRatio));
    }

    // they sort by value like the others; rows without a value are last both ways
    void sortByTheNewColumns()
    {
        TransferModel m(nullptr, false);
        QHash<QString, FileTraffic> t;
        const struct { const char *id; qint64 size; int down, up; qint64 session, total; } rows[] = {
            {"a", 1000, 5, 0, 10, 2000}, {"b", 5000, 900, 30, 0, 2500}, {"c", 100, 0, 1200, 99, 90}};
        for (const auto &r : rows) {
            TransferInfo x;
            x.id = QString::fromLatin1(r.id);
            x.name = x.id;
            m.addTransfer(x);
            t.insert(x.id, FileTraffic{r.size, r.down, r.up, r.session, r.total});
        }
        m.setTraffic(t);
        const auto order = [&m] {
            QString s;
            for (int r = 0; r < m.rowCount(); ++r)
                s += m.index(r, 0).data(IdRole).toString();
            return s;
        };
        const struct { int col; const char *asc, *desc; } want[] = {{transfers::DFileDown, "abc", "bac"}, {transfers::DFileUp, "bca", "cba"},
                                                                    {transfers::DSession, "bac", "cab"}, {transfers::DTotal, "cab", "bac"},
                                                                    {transfers::DRatio, "bca", "acb"}};
        for (const auto &w : want) {
            m.sort(w.col, Qt::AscendingOrder);
            QCOMPARE(order(), QString::fromLatin1(w.asc));
            m.sort(w.col, Qt::DescendingOrder);
            QCOMPARE(order(), QString::fromLatin1(w.desc));
        }
        // new numbers move the rows
        m.setSortInterval(0);
        t[QStringLiteral("b")].uploadedTotal = 500000;
        m.setTraffic(t);
        QTRY_COMPARE(order(), QStringLiteral("bac"));
        // [up-615] issue 65: sorted by Up Speed, a file that uploads now moves among the rows with a speed; the rows
        // without one (no speed, or no numbers at all) stay last in both directions
        m.sort(transfers::DFileUp, Qt::DescendingOrder);
        QCOMPARE(order(), QStringLiteral("cba"));
        t[QStringLiteral("a")].rateUpBps = 140000;
        m.setTraffic(t);
        QTRY_COMPARE(order(), QStringLiteral("acb"));
        TransferInfo d;
        d.id = d.name = QStringLiteral("d");
        m.addTransfer(d);
        t[QStringLiteral("b")].rateUpBps = 0;
        t[QStringLiteral("c")].rateUpBps = 0;
        m.setTraffic(t);
        QTRY_COMPARE(order(), QStringLiteral("abcd"));
        m.sort(transfers::DFileUp, Qt::AscendingOrder);
        QCOMPARE(order(), QStringLiteral("abcd"));
        QVERIFY(!m.index(3, transfers::DFileUp).data().isValid());
        QCOMPARE(m.index(0, transfers::DFileUp).data().toString(), fmt::rate(140000));
    }

    // ------------------------------------------------------------------------------ #3 status line

    void totalsWhereThereIsRoom()
    {
        StatusBar *bar = m_app.mw->statusBar();
        m_app.mw->showPage(QStringLiteral("shared"));
        m_app.mw->resize(1024, 689);
        const qint64 down = m_app.core->bandwidth()->filesDownloaded();
        QTRY_VERIFY_WITH_TIMEOUT(bar->shownSummary().contains(QStringLiteral("Free ")), 5000);   // the disk was read
        const QString full = bar->shownSummary();
        QVERIFY2(full.startsWith(QStringLiteral("Downloaded ") + fmt::size(down)), qPrintable(full));
        QVERIFY2(full.contains(QStringLiteral("Uploaded ")), qPrintable(full));

        // less room: shorter, then nothing; the fields never change and are never painted over
        int lastLength = int(full.size()), shorter = 0;
        for (const QString &field : {QString(60, QLatin1Char('x')), QString(90, QLatin1Char('x')), QString(120, QLatin1Char('x')),
                                     QString(200, QLatin1Char('x'))}) {
            bar->setFields({field});
            const int len = int(bar->shownSummary().size());
            QVERIFY(len <= lastLength);
            shorter += len < lastLength;
            lastLength = len;
        }
        QCOMPARE(lastLength, 0);
        QVERIFY(shorter >= 2);
        m_app.mw->resize(m_app.mw->minimumSize());
        m_app.mw->showPage(QStringLiteral("transfers"));
        QTest::qWait(20);
        QVERIFY(bar->shownSummary() != full);
        QVERIFY(!bar->fields().isEmpty());
        m_app.mw->resize(1024, 689);
    }

    void freeSpaceOfAFolderThatIsNotThereYet()
    {
        FreeSpace f;
        QCOMPARE(f.bytes(), qint64(-1));
        f.read(m_dir.filePath(QStringLiteral("not/yet/there")));
        QTRY_VERIFY(f.bytes() > 0);
        QCOMPARE(freeBytesOf(QString()), qint64(-1));
    }

    // ------------------------------------------------------------------------------ #17 folder

    void searchMenuDownloadTo()
    {
        m_app.mw->showPage(QStringLiteral("search"));
        SearchTab *t = searchTab();
        t->setTexts(QStringLiteral("velorine"), QString());
        t->startSearch();
        QTRY_VERIFY(t->model()->hitCount() > 0);
        t->flushPending();
        const int row = selectFile();
        QVERIFY(row >= 0);
        QSignalSpy added(ts(), &TransferService::transferAdded);

        // plain: at once, into the incoming folder, nothing is asked or remembered
        t->downloadSelected();
        QCOMPARE(added.size(), 1);
        QCOMPARE(folderOf(added.takeFirst().first().value<TransferInfo>().id), QFileInfo(ts()->incomingDir()).absoluteFilePath());
        QVERIFY(savefolder::recent(st()).isEmpty());

        QVERIFY(selectFile(row + 1) >= 0);
        t->showContextMenu(t->list()->currentIndex(), t->mapToGlobal(QPoint(50, 50)));
        QAction *to = uib::menuAction(uib::openMenu(), QStringLiteral("Download To"));
        QVERIFY(to && to->menu());
        QVERIFY(!to->toolTip().isEmpty());
        m_chosen = folder("music & more");
        QCOMPARE(to->menu()->actions().size(), 1);   // nothing used yet: only "Choose Folder..."
        to->menu()->actions().last()->trigger();
        uib::closeMenus();
        QTRY_COMPARE(added.size(), 1);
        QCOMPARE(folderOf(added.takeFirst().first().value<TransferInfo>().id), m_chosen);
        QCOMPARE(savefolder::recent(st()), QStringList{m_chosen});
        QVERIFY(m_boxes.isEmpty());

        // now it is offered
        t->showContextMenu(t->list()->currentIndex(), t->mapToGlobal(QPoint(50, 50)));
        to = uib::menuAction(uib::openMenu(), QStringLiteral("Download To"));
        QVERIFY(to && to->menu());
        QVERIFY(to->menu()->actions().first()->text().endsWith(QStringLiteral("music && more")));
        uib::closeMenus();
    }

    void checkedBeforeTheStart()
    {
        int started = 0;
        const auto run = [&](const QString &dir, qint64 bytes) {
            savefolder::startChecked(m_app.mw, st(), dir, bytes, [&started] { ++started; });
        };
        run(QString(), 1);   // the incoming folder: at once
        QCOMPARE(started, 1);
        m_boxes.clear();
        run(m_dir.filePath(QStringLiteral("unplugged")), 1);
        QTRY_COMPARE(m_boxes.size(), 1);
        QVERIFY2(m_boxes.first().contains(QStringLiteral("is not there")), qPrintable(m_boxes.first()));
        // too large for the disk: asked; No = nothing starts and the folder is not remembered
        const QString ok = folder("ok");
        m_boxAnswer = false;
        run(ok, qint64(1) << 60);
        QTRY_COMPARE(m_boxes.size(), 2);
        QVERIFY2(m_boxes.last().contains(QStringLiteral("free")), qPrintable(m_boxes.last()));
        QCOMPARE(started, 1);
        QVERIFY(!savefolder::recent(st()).contains(ok));
        m_boxAnswer = true;
        run(ok, qint64(1) << 60);
        QTRY_COMPARE(started, 2);
        QVERIFY(QDir(ok).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot));   // the probe is gone
#ifdef Q_OS_UNIX
        const QString locked = folder("locked");
        QFile::setPermissions(locked, QFile::ReadOwner | QFile::ExeOwner);
        if (QFileInfo(locked).isWritable())
            QSKIP("this user writes everywhere");
        m_boxes.clear();
        run(locked, 1);
        QTRY_COMPARE(m_boxes.size(), 1);
        QVERIFY2(m_boxes.first().contains(QStringLiteral("cannot write")), qPrintable(m_boxes.first()));
        QCOMPARE(started, 2);
        QFile::setPermissions(locked, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
#endif
    }

    void fileDownloadDialogHasTheBox()
    {
        m_app.mw->showPage(QStringLiteral("search"));
        QVERIFY(selectFile(5) >= 0);
        const QString dir = folder("from the dialog");
        SearchTab::s_resumeDialogHook = [&](FileDownloadDialog *d) {
            d->choose(0);
            [&] { QVERIFY(d->folderBox()->isEnabled()); }();
            d->folderBox()->setFolder(dir);
            d->accept();
            return true;
        };
        QSignalSpy added(ts(), &TransferService::transferAdded);
        searchTab()->manuallyResumeSelected();
        SearchTab::s_resumeDialogHook = nullptr;
        QTRY_COMPARE(added.size(), 1);
        QCOMPARE(folderOf(added.first().first().value<TransferInfo>().id), dir);
    }

    void linksAddedByHand()
    {
        const QString dir = folder("isos");
        QString sawFirst;
        TransfersPage::s_addLinkHook = [&](AddLinkDialog *d) {
            sawFirst = d->folderBox()->folder();
            d->setText(QStringLiteral("magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567&dn=debian.iso&xl=1000"));
            d->folderBox()->setFolder(dir);
            return true;
        };
        QSignalSpy added(ts(), &TransferService::transferAdded);
        page()->pasteLinks();
        TransfersPage::s_addLinkHook = nullptr;
        QVERIFY(sawFirst.isEmpty());   // the incoming folder, unless another one is chosen
        QTRY_COMPARE(added.size(), 1);
        QCOMPARE(folderOf(added.first().first().value<TransferInfo>().id), dir);
        QCOMPARE(savefolder::recent(st()).value(0), dir);
    }

    void theBox()
    {
        SaveFolderBox box(st());
        QCOMPARE(box.folder(), QString());
        m_chosen.clear();   // cancelled
        box.setCurrentIndex(box.count() - 1);
        emit box.activated(box.count() - 1);
        QCOMPARE(box.currentIndex(), 0);
        m_chosen = folder("new one");
        box.setCurrentIndex(box.count() - 1);
        emit box.activated(box.count() - 1);
        QCOMPARE(box.folder(), m_chosen);
        QVERIFY(box.currentText().endsWith(QStringLiteral("new one")));
        QCOMPARE(savefolder::sizeInLink(QStringLiteral("ed2k://|file|ubuntu.iso|4711|0123456789abcdef0123456789abcdef|/")), qint64(4711));
        QCOMPARE(savefolder::sizeInLink(QStringLiteral("magnet:?xt=urn:btih:00&xl=815")), qint64(815));
        QCOMPARE(savefolder::sizeInLink(QStringLiteral("https://example.org/a.torrent")), qint64(0));
    }
};

QTEST_MAIN(TstUil)
#include "tst_uil.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-612] The two questions before a download that meets a file that is here already, with the demo core; the
// engine's side is tests/engine/tst_engine_exist.cpp. Invented names.
//   textsOneAndMany        what the question of a waiting torrent says: the file or the count and the first five, the
//                          folder, the size, that "Use my file" changes a file that is not the same
//   outsideNames           names from a torrent with "&", "<b>", a line break and 300 characters: plain text in both
//                          questions, on one line each, shortened to fit (every drawn line fits its label), the titles
//                          OctoMX's own
//   keyboard               Enter is "Save under a new name", Escape closes without an answer, Tab reaches every button
//   opensByItself          existingFilesFound opens the question (not modal); the buttons give their answer; closing
//                          leaves the row waiting and the row (double click, its menu) opens it again
//   trayThenBack           minimised: nothing opens; back: it opens
//   hereQuestion           "You already have this file": Cancel is the default; several at once: one question;
//                          "Download again" starts them as again; Open folder keeps it open; a torrent row has no
//                          "Download again"
//   hereLooksOffThread     the window does not wait for the disk: the look runs in a thread; a file gone since: no
//                          question, it starts
//   windowStartsAsk        a link of the window starts with IfExists::Ask; of the command line with NewName and no
//                          question
//   clearCompleteAsks      [clear-612] (#62) Transfers ▸ Clear Complete asks first: how many finished downloads leave the
//                          list (one, many; torrents among them or not); Cancel (the default, also Esc and Enter) leaves
//                          every row; Clear takes the finished rows and only them. [mine-612] torrents that have
//                          stopped seeding (seed limit or paused: sharing 0; all while seeding is off) have their own
//                          sentence: they stay stopped
//   clearCompleteCounts    none finished: no question (it does what it did); rows the filter hides are counted
//   pictures               MX_EXIST_SHOTS=<folder>: both questions, classic and modern dark
#include <QtCore/QFile>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>

#include "uib_helpers.h"
#include "mx/settings_keys.h"
#include "ui/dialogs/exist_dialogs.h"
#include "ui/exist_ask.h"
#include "ui/kit/core_text.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/text_filter.h"
#include "ui/kit/theme_manager.h"
#include "ui/kit/widgets.h"
#include "ui/main_window.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/transfers_page.h"

using namespace mx;
using namespace mx::ui;

namespace {

TransferInfo waitingRow(const QString &id, const QString &folder, int files)
{
    TransferInfo t;
    t.id = id;
    t.name = QStringLiteral("Sample Show Season 2");
    t.isBundle = files > 1;
    t.state = TransferState::Queued;
    t.statusText = MX_TT("Waiting: a file of this name is in its folder");
    t.networks << Net::BitTorrent;
    t.hashes.btih = QByteArray(20, char(0x5a));
    t.existWait = 2;
    t.existFolder = folder;
    for (int i = 0; i < files; ++i)
        t.existFiles << (files > 1 ? QStringLiteral("Sample Show Season 2/2x0%1 Episode.mkv").arg(i + 1)
                                   : QStringLiteral("Sample Single Clip.bin"));
    t.existSameSize = files > 1 ? 2 : 1;
    t.size = 1000000;
    return t;
}

} // namespace

class TstExist : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;

    ExistingFilesDialog *shown(int ms = 3000)
    {
        ExistingFilesDialog *d = nullptr;
        (void)QTest::qWaitFor([&] {
            ExistAsk *ea = ExistAsk::of(m_app.mw);
            d = ea ? ea->window() : nullptr;
            return d && d->isVisible();
        }, ms);
        return d && d->isVisible() ? d : nullptr;
    }
    TransferInfo row(const QString &id) { return m_app.core->transfers()->transfer(id); }
    // the row of a download in Transfers (a view index)
    QModelIndex viewRow(MxListView *l, const QString &id)
    {
        auto *model = qobject_cast<TransferModel *>(l->model());
        for (int r = 0; model && r < model->rowCount(); ++r)
            if (model->transferAt(r).id == id)
                return l->mapFromSource(model->index(r, 0));
        return {};
    }
    MxListView *downloadList()
    {
        m_app.mw->showPage(QStringLiteral("transfers"));
        auto *tp = qobject_cast<TransfersPage *>(m_app.mw->page(QStringLiteral("transfers")));
        return tp ? tp->downloadList() : nullptr;
    }
    QString makeFile(const QString &name)
    {
        const QString p = m_dir.filePath(QStringLiteral("incoming/") + name);
        QDir().mkpath(QFileInfo(p).absolutePath());
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly))
            return {};
        f.write(QByteArray(1000, 'u'));
        return p;
    }
    TransferInfo finishedRow(const QString &id, const QString &name, char hash)
    {
        TransferInfo t;
        t.id = id;
        t.name = name;
        t.state = TransferState::Completed;
        t.size = t.done = 1000;
        t.hashes.ed2k = QByteArray(16, hash);
        t.savePath = m_dir.filePath(QStringLiteral("incoming"));
        t.networks << Net::ED2K;
        return t;
    }
    SearchHit hitOf(const QString &name, char hash)
    {
        SearchHit h;
        h.fileName = name;
        h.size = 1000;
        h.hashes.ed2k = QByteArray(16, hash);
        SearchSource s;
        s.net = Net::ED2K;
        h.sources << s;
        return h;
    }

    TransfersPage *transfersPage()
    {
        m_app.mw->showPage(QStringLiteral("transfers"));
        return qobject_cast<TransfersPage *>(m_app.mw->page(QStringLiteral("transfers")));
    }
    // the download list holds only these: finished rows (the first `torrents` of them torrents, the `stopped` after them
    // torrents that do not seed: sharing 0) and one that runs
    QStringList clearRows(int finished, int torrents, const QString &prefix, int stopped = 0)
    {
        TransferService *ts = m_app.core->transfers();
        ts->clearCompleted();
        for (const TransferInfo &t : ts->downloads())
            ts->removeDownload(t.id, FileRemoval::Keep);
        QStringList ids;
        for (int i = 0; i < finished; ++i) {
            TransferInfo t = finishedRow(prefix + QString::number(i), QStringLiteral("Sample %1 Clip %2.bin").arg(prefix).arg(i), char('K' + i));
            if (i < torrents + stopped) {
                t.hashes.btih = QByteArray(20, char('t' + i));
                t.networks = {Net::BitTorrent};
                t.sharing = i < torrents ? 1 : 0;
            }
            mockInsertDownload(m_app.core, t);
            ids << t.id;
        }
        TransferInfo run = finishedRow(prefix + QStringLiteral("run"), QStringLiteral("Sample %1 Running.bin").arg(prefix), 'J');
        run.state = TransferState::Transferring;
        run.done = 10;
        mockInsertDownload(m_app.core, run);
        return ids;
    }
    QPushButton *clearButton() { return transfersPage()->findChild<QPushButton *>(QStringLiteral("dlClearComplete")); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_app.start(m_dir.path() + QStringLiteral("/p"));
        QVERIFY(ExistAsk::of(m_app.mw));
    }
    void cleanupTestCase()
    {
        AlreadyHereDialog::s_execHook = nullptr;
        AlreadyHereDialog::s_openHook = nullptr;
        m_app.stop();
    }
    void cleanup()
    {
        uib::closeMenus();
        if (ExistAsk *ea = ExistAsk::of(m_app.mw))
            while (ExistingFilesDialog *d = ea->window()) {
                d->close();
                QTest::qWait(20);
            }
        AlreadyHereDialog::s_execHook = nullptr;
        AlreadyHereDialog::s_openHook = nullptr;
    }

    void textsOneAndMany()
    {
        // the texts take the folder as a string: a short one of its own, whatever the temporary folder is (a long one, as
        // the Mac's, is shortened in the middle: below)
        const QString folder = QDir::toNativeSeparators(QStringLiteral("/srv/incoming"));
        ExistTexts one = existTexts(waitingRow(QStringLiteral("x1"), folder, 1));
        QVERIFY2(one.what.contains(QStringLiteral("\"Sample Single Clip.bin\"")) && one.what.contains(folder), qPrintable(one.what));
        {   // a long folder: its beginning and its end are named, the middle is left out
            const QString longFolder = QDir::toNativeSeparators(QStringLiteral("/srv/") + QString(30, QLatin1Char('x')) + QLatin1Char('/')
                                                                + QString(30, QLatin1Char('y')) + QLatin1Char('/') + QString(30, QLatin1Char('z'))
                                                                + QStringLiteral("/incoming"));
            const ExistTexts l = existTexts(waitingRow(QStringLiteral("x1l"), longFolder, 1));
            QVERIFY2(!l.what.contains(longFolder), qPrintable(l.what));
            QVERIFY2(l.what.contains(QStringLiteral("...")) && l.what.endsWith(QDir::toNativeSeparators(QStringLiteral("/incoming."))), qPrintable(l.what));
            QVERIFY2(l.what.contains(QDir::toNativeSeparators(QStringLiteral("/srv/"))), qPrintable(l.what));
        }
        QVERIFY(one.list.isEmpty());
        QCOMPARE(one.size, QStringLiteral("It has the same size as the file of the download."));
        QVERIFY2(one.useMine.contains(QStringLiteral("If it is not the same file, it is changed.")), qPrintable(one.useMine));
        QVERIFY2(one.newName.contains(QStringLiteral("\"Sample Single Clip (2).bin\"")), qPrintable(one.newName));
        QCOMPARE(one.newButton, QStringLiteral("Save under a new name"));
        QCOMPARE(one.mineButton, QStringLiteral("Use my file"));
        TransferInfo t = waitingRow(QStringLiteral("x7"), folder, 7);
        ExistTexts many = existTexts(t);
        QVERIFY2(many.what.startsWith(QStringLiteral("7 files of \"Sample Show Season 2\" are already in")), qPrintable(many.what));
        QCOMPARE(many.list.split(QLatin1Char('\n')).size(), 6);   // five and "and 2 more"
        QVERIFY(many.list.endsWith(QStringLiteral("and 2 more")));
        QCOMPARE(many.size, QStringLiteral("2 of them have the same size as the files of the download."));
        QVERIFY(many.useMine.contains(QStringLiteral("Files that are not the same are changed.")));
        QVERIFY2(many.newName.contains(QStringLiteral("\"Sample Show Season 2 (2)\"")), qPrintable(many.newName));
        t.existSameSize = 0;
        QCOMPARE(existTexts(t).size, QStringLiteral("None of them has the same size as the files of the download."));
        // no "replace" anywhere
        for (const ExistTexts &x : {one, many})
            for (const QString &s : {x.what, x.size, x.wait, x.newName, x.useMine, x.newButton, x.mineButton})
                QVERIFY2(!s.contains(QStringLiteral("eplace")), qPrintable(s));
    }

    void outsideNames()
    {
        const QString odd = QStringLiteral("Clip & <b>Bold<i>\nSecond line ") + QString(300, QLatin1Char('x')) + QStringLiteral(" end");
        // every line a label draws fits it, and nothing of a name breaks a line
        const auto fits = [](QWidget *dlg) {
            const QList<WrapLabel *> labels = dlg->findChildren<WrapLabel *>();
            QVERIFY(!labels.isEmpty());
            for (WrapLabel *l : labels) {
                const QFontMetrics fm(l->font());
                for (const QString &line : l->wrappedLines())
                    QVERIFY2(fm.horizontalAdvance(line) <= l->width(), qPrintable(QStringLiteral("%1: %2 px in %3: %4")
                                                                                     .arg(l->objectName()).arg(fm.horizontalAdvance(line)).arg(l->width()).arg(line)));
            }
        };
        for (int files : {1, 3}) {
            TransferInfo t = waitingRow(QStringLiteral("o%1").arg(files), QDir::toNativeSeparators(QStringLiteral("/srv/incoming")), files);
            t.name = odd;
            for (QString &f : t.existFiles)
                f = files > 1 ? odd + QStringLiteral("/") + odd + QStringLiteral(".mkv") : odd + QStringLiteral(".bin");
            const ExistTexts x = existTexts(t);
            for (const QString &s : {x.what, x.size, x.wait, x.newName, x.useMine})
                QVERIFY2(!s.contains(QLatin1Char('\n')) && !s.contains(QString(300, QLatin1Char('x'))), qPrintable(s));
            QVERIFY2(x.what.contains(QStringLiteral("\"Clip & <b>Bold<i> Second line ")), qPrintable(x.what));
            if (files > 1) QCOMPARE(x.list.split(QLatin1Char('\n')).size(), files);
            ExistingFilesDialog d(t, m_app.mw);
            QCOMPARE(d.windowTitle(), QStringLiteral("File Already There"));
            d.show();
            QVERIFY(QTest::qWaitForWindowExposed(&d));
            fits(&d);
        }
        HereFile h;
        h.path = QDir(m_dir.path()).filePath(QString(odd).replace(QLatin1Char('\n'), QLatin1Char(' ')) + QStringLiteral(".pdf"));
        HereFile h2 = h;
        h2.path = QDir(m_dir.path()).filePath(odd + QStringLiteral(".flac"));
        const HereTexts ht = hereTexts({h, h2});
        for (const QString &line : ht.list.split(QLatin1Char('\n')))
            QVERIFY2(line.startsWith(QStringLiteral("\"Clip & <b>Bold<i> Second line ")) && !line.contains(QString(300, QLatin1Char('x'))), qPrintable(line));
        AlreadyHereDialog d({h, h2}, m_app.mw);
        QCOMPARE(d.windowTitle(), QStringLiteral("Already Here"));
        d.show();
        QVERIFY(QTest::qWaitForWindowExposed(&d));
        fits(&d);
    }

    void keyboard()
    {
        ExistingFilesDialog d(waitingRow(QStringLiteral("k1"), m_dir.path(), 1), m_app.mw);
        d.show();
        QVERIFY(QTest::qWaitForWindowExposed(&d));
        QVERIFY(d.newNameButton()->isDefault());
        QVERIFY(!d.useMineButton()->isDefault() && !d.cancelButton()->isDefault());
        for (QPushButton *b : {d.newNameButton(), d.useMineButton(), d.cancelButton()}) {
            QVERIFY(b->focusPolicy() & Qt::TabFocus);
            QVERIFY(!b->toolTip().isEmpty());
        }
        d.activateWindow();
        QTest::keyClick(&d, Qt::Key_Return);
        QCOMPARE(d.answer(), int(IfExists::NewName));
        ExistingFilesDialog e(waitingRow(QStringLiteral("k2"), m_dir.path(), 1), m_app.mw);
        e.show();
        QVERIFY(QTest::qWaitForWindowExposed(&e));
        QTest::keyClick(&e, Qt::Key_Escape);
        QCOMPARE(e.answer(), ExistingFilesDialog::kNoAnswer);
        QVERIFY(!e.isVisible());
        // the buttons fit their texts and the dialog
        ExistingFilesDialog f(waitingRow(QStringLiteral("k3"), m_dir.path(), 7), m_app.mw);
        for (QPushButton *b : {f.newNameButton(), f.useMineButton(), f.cancelButton()}) {
            QVERIFY(b->geometry().right() < f.width());
            QVERIFY(b->fontMetrics().horizontalAdvance(b->text()) < b->width());
        }
    }

    void opensByItself()
    {
        TransferService *ts = m_app.core->transfers();
        mockInsertDownload(m_app.core, waitingRow(QStringLiteral("e1"), m_dir.path(), 1));
        emit ts->existingFilesFound(QStringLiteral("e1"));
        ExistingFilesDialog *d = shown();
        QVERIFY(d);
        QVERIFY(!d->isModal());
        QCOMPARE(d->windowModality(), Qt::NonModal);
        QCOMPARE(d->property("transferId").toString(), QStringLiteral("e1"));
        // closed: no answer, the row still waits
        d->close();
        QTRY_VERIFY(!ExistAsk::of(m_app.mw)->window());
        QCOMPARE(row(QStringLiteral("e1")).existWait, 2);
        // the row: a double click opens it again
        MxListView *list = downloadList();
        QVERIFY(list);
        QModelIndex vi;
        QTRY_VERIFY((vi = viewRow(list, QStringLiteral("e1"))).isValid());
        emit list->rowActivated(vi);
        d = shown();
        QVERIFY(d);
        // Use my file: the answer
        d->useMineButton()->click();
        QTRY_COMPARE(row(QStringLiteral("e1")).existWait, 0);
        QCOMPARE(ts->property("mockExistAnswer").toInt(), int(IfExists::UseMine));
        // two at once: one after the other; Cancel removes the row
        mockInsertDownload(m_app.core, waitingRow(QStringLiteral("e2"), m_dir.path(), 3));
        mockInsertDownload(m_app.core, waitingRow(QStringLiteral("e3"), m_dir.path(), 1));
        emit ts->existingFilesFound(QStringLiteral("e2"));
        emit ts->existingFilesFound(QStringLiteral("e3"));
        d = shown();
        QVERIFY(d);
        QCOMPARE(d->property("transferId").toString(), QStringLiteral("e2"));
        QCOMPARE(ExistAsk::of(m_app.mw)->pending(), QStringList{QStringLiteral("e3")});
        d->cancelButton()->click();
        QTRY_VERIFY(row(QStringLiteral("e2")).id.isEmpty());
        QTRY_VERIFY((d = shown()) && d->property("transferId").toString() == QStringLiteral("e3"));
        d->newNameButton()->click();
        QTRY_COMPARE(row(QStringLiteral("e3")).existWait, 0);
        QCOMPARE(ts->property("mockExistAnswer").toInt(), int(IfExists::NewName));
    }

    void rowMenu()
    {
        mockInsertDownload(m_app.core, waitingRow(QStringLiteral("m1"), m_dir.path(), 1));
        MxListView *list = downloadList();
        QVERIFY(list);
        uib::closeMenus();
        QModelIndex vi;
        QTRY_VERIFY((vi = viewRow(list, QStringLiteral("m1"))).isValid());
        QVERIFY(vi.isValid());
        list->setCurrentIndex(vi);
        list->selectionModel()->select(vi, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        emit list->contextMenuAt(vi, list->viewport()->mapToGlobal(list->visualRect(vi).center()));
        QMenu *open = nullptr;
        QTRY_VERIFY((open = uib::openMenu()));
        QAction *a = open->findChild<QAction *>(QStringLiteral("existAnswerAction"));
        QVERIFY(a && a->isEnabled());
        QCOMPARE(a->text(), QStringLiteral("Files Already There..."));
        a->trigger();
        uib::closeMenus();
        ExistingFilesDialog *d = shown();
        QVERIFY(d);
        QCOMPARE(d->property("transferId").toString(), QStringLiteral("m1"));
        d->newNameButton()->click();
        QTRY_COMPARE(row(QStringLiteral("m1")).existWait, 0);
    }

    void trayThenBack()
    {
        mockInsertDownload(m_app.core, waitingRow(QStringLiteral("t1"), m_dir.path(), 1));
        m_app.mw->showMinimized();
        QTRY_VERIFY(m_app.mw->isMinimized());
        emit m_app.core->transfers()->existingFilesFound(QStringLiteral("t1"));
        QTest::qWait(200);
        QVERIFY(!ExistAsk::of(m_app.mw)->window());
        QCOMPARE(ExistAsk::of(m_app.mw)->pending(), QStringList{QStringLiteral("t1")});
        m_app.mw->showNormal();
        ExistingFilesDialog *d = shown();
        QVERIFY(d);
        d->newNameButton()->click();
        QTRY_COMPARE(row(QStringLiteral("t1")).existWait, 0);
    }

    void hereQuestion()
    {
        const QString pa = makeFile(QStringLiteral("Sample Lecture Notes.pdf"));
        const QString pb = makeFile(QStringLiteral("Sample Field Recording.flac"));
        QVERIFY(!pa.isEmpty() && !pb.isEmpty());
        mockInsertDownload(m_app.core, finishedRow(QStringLiteral("h1"), QStringLiteral("Sample Lecture Notes.pdf"), 'a'));
        mockInsertDownload(m_app.core, finishedRow(QStringLiteral("h2"), QStringLiteral("Sample Field Recording.flac"), 'b'));
        TransferService *ts = m_app.core->transfers();
        HereTexts one = hereTexts(ts->hereForHit(hitOf(QStringLiteral("x"), 'a')));
        QCOMPARE(one.question, QStringLiteral("You already have this file. Download it again?"));
        QVERIFY2(one.list.contains(QStringLiteral("\"Sample Lecture Notes.pdf\" in ")), qPrintable(one.list));
        QVERIFY(one.canAgain && one.onlyOnce.isEmpty());
        // the dialog: Cancel is the default and has the focus; Open folder keeps it open
        {
            AlreadyHereDialog d(ts->hereForHit(hitOf(QStringLiteral("x"), 'a')), m_app.mw);
            QVERIFY(d.cancelButton()->isDefault() && !d.againButton()->isDefault() && !d.folderButton()->isDefault());
            QString opened;
            AlreadyHereDialog::s_openHook = [&](const QString &p) { opened = p; };
            d.show();
            QVERIFY(QTest::qWaitForWindowExposed(&d));
            d.folderButton()->click();
            QCOMPARE(QDir::cleanPath(opened), QDir::cleanPath(pa));
            QVERIFY(d.isVisible());
            QTest::keyClick(&d, Qt::Key_Return);
            QCOMPARE(d.choice(), AlreadyHereDialog::Cancel);
        }
        // several at once: one question, Cancel starts none of them
        const int before = int(ts->downloads().size());
        int asked = 0;
        QStringList listed;
        AlreadyHereDialog::s_execHook = [&](AlreadyHereDialog *d) {
            ++asked;
            listed = d->texts().list.split(QLatin1Char('\n'));
            return int(AlreadyHereDialog::Cancel);
        };
        const auto starts = [&] {
            QList<CheckedStart> l;
            for (char c : {'a', 'b'}) {
                const SearchHit h = hitOf(QStringLiteral("Sample %1").arg(c), c);
                l << CheckedStart{ts->hereForHit(h), [ts, h](bool) { return ts->downloadHit(h, {}, true); }, QString(QLatin1Char(c))};
            }
            return l;
        };
        startChecked(m_app.mw, m_app.core, starts());
        QTRY_COMPARE(asked, 1);
        QCOMPARE(listed.size(), 2);
        QTRY_COMPARE(checksRunning(), 0);
        QCOMPARE(int(ts->downloads().size()), before);
        // Download again: both start, as again, with the window's question for files in the way
        AlreadyHereDialog::s_execHook = [&](AlreadyHereDialog *) {
            ++asked;
            return int(AlreadyHereDialog::Again);
        };
        StartedList later;
        startChecked(m_app.mw, m_app.core, starts(), [&](const StartedList &l) { later = l; });
        QTRY_COMPARE(later.size(), 2);
        QCOMPARE(asked, 2);
        QCOMPARE(int(ts->downloads().size()), before + 2);
        QCOMPARE(ts->property("mockAgain").toBool(), true);
        QCOMPARE(ts->property("mockIfExists").toInt(), int(IfExists::Ask));
        // a torrent row of the list: no "Download again"
        HereFile tor;
        tor.path = pa;
        tor.torrentRow = true;
        AlreadyHereDialog t({tor}, m_app.mw);
        QVERIFY(!t.texts().canAgain);
        QVERIFY(t.againButton()->isHidden());
        QVERIFY(!t.texts().onlyOnce.isEmpty());
    }

    void hereLooksOffThread()
    {
        const QString pc = makeFile(QStringLiteral("Sample Map Pack.zip"));
        mockInsertDownload(m_app.core, finishedRow(QStringLiteral("g1"), QStringLiteral("Sample Map Pack.zip"), 'c'));
        TransferService *ts = m_app.core->transfers();
        const SearchHit h = hitOf(QStringLiteral("Sample Map Pack.zip"), 'c');
        int asked = 0;
        AlreadyHereDialog::s_execHook = [&](AlreadyHereDialog *) {
            ++asked;
            return int(AlreadyHereDialog::Cancel);
        };
        // the question comes after the look, never in the call
        startChecked(m_app.mw, m_app.core, {CheckedStart{ts->hereForHit(h), [ts, h](bool) { return ts->downloadHit(h); }, {}}});
        QCOMPARE(asked, 0);
        QTRY_COMPARE(asked, 1);
        // the file is gone: no question, it starts as any start
        QVERIFY(QFile::remove(pc));
        StartedList later;
        startChecked(m_app.mw, m_app.core, {CheckedStart{ts->hereForHit(h), [ts, h](bool) { return ts->downloadHit(h); }, QStringLiteral("g")}},
                     [&](const StartedList &l) { later = l; });
        QTRY_COMPARE(later.size(), 1);
        QCOMPARE(asked, 1);
        QCOMPARE(ts->property("mockAgain").toBool(), false);
        QCOMPARE(ts->property("mockIfExists").toInt(), int(IfExists::Ask));
    }

    void windowStartsAsk()
    {
        TransferService *ts = m_app.core->transfers();
        m_app.mw->addLinks({QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample+Window+Pack").arg(QString(40, QLatin1Char('1')))});
        QCOMPARE(ts->property("mockIfExists").toInt(), int(IfExists::Ask));
        m_app.mw->addLinks({QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample+System+Pack").arg(QString(40, QLatin1Char('2')))}, {}, -1, false);
        QCOMPARE(ts->property("mockIfExists").toInt(), int(IfExists::NewName));
        // after a start nothing stays in the window's mode (the local API's starts are its own)
        DownloadRequest r;
        r.name = QStringLiteral("Sample Api File.bin");
        r.hashes.ed2k = QByteArray(16, 'z');
        ts->download(r);
        QCOMPARE(ts->property("mockIfExists").toInt(), int(IfExists::NewName));
    }

    void clearCompleteAsks_data()
    {
        QTest::addColumn<int>("finished");
        QTest::addColumn<int>("torrents");
        QTest::addColumn<int>("stopped");
        QTest::addColumn<bool>("seedOff");
        QTest::newRow("one") << 1 << 0 << 0 << false;
        QTest::newRow("one torrent") << 1 << 1 << 0 << false;
        QTest::newRow("many") << 4 << 0 << 0 << false;
        QTest::newRow("many, one torrent") << 4 << 1 << 0 << false;
        QTest::newRow("many, torrents") << 4 << 3 << 0 << false;
        QTest::newRow("one stopped torrent") << 1 << 0 << 1 << false;
        QTest::newRow("many, one stopped") << 4 << 2 << 1 << false;
        QTest::newRow("many, stopped") << 4 << 1 << 3 << false;
        QTest::newRow("seeding off") << 4 << 0 << 2 << true;   // two rows that would seed, seeding is off: both stopped
    }
    void clearCompleteAsks()
    {
        QFETCH(int, finished);
        QFETCH(int, torrents);
        QFETCH(int, stopped);
        QFETCH(bool, seedOff);
        TransferService *ts = m_app.core->transfers();
        Settings *st = m_app.core->settings();
        const QVariant seedWas = st->value(QString(keys::bt::SeedCompleted));
        st->setValue(QString(keys::bt::SeedCompleted), !seedOff);
        const QStringList ids = seedOff ? clearRows(finished, stopped, QStringLiteral("cc")) : clearRows(finished, torrents, QStringLiteral("cc"), stopped);
        int asked = 0;
        ClearTexts texts;
        ClearCompleteDialog::s_execHook = [&](ClearCompleteDialog *d) {
            ++asked;
            texts = d->texts();
            return int(QDialog::Rejected);
        };
        clearButton()->click();
        QCOMPARE(asked, 1);
        QCOMPARE(texts.title, QStringLiteral("Clear Complete"));
        QCOMPARE(texts.question, finished == 1 ? QStringLiteral("Remove the finished download from the list?")
                                               : QStringLiteral("Remove the %1 finished downloads from the list?").arg(finished));
        QCOMPARE(texts.keep, finished == 1 ? QStringLiteral("Its files stay on the disk: nothing is deleted.")
                                           : QStringLiteral("Their files stay on the disk: nothing is deleted."));
        if (torrents == 0)
            QVERIFY(texts.torrents.isEmpty());
        else if (finished == 1)
            QCOMPARE(texts.torrents, QStringLiteral("It is a torrent: it goes on seeding while its files are shared, and it is in the list "
                                                    "again when you add it again."));
        else if (torrents == 1)
            QCOMPARE(texts.torrents, QStringLiteral("One of them is a torrent: it goes on seeding while its files are shared, and it is in "
                                                    "the list again when you add it again."));
        else
            QCOMPARE(texts.torrents, QStringLiteral("%1 of them are torrents: each goes on seeding while its files are shared, and is in "
                                                    "the list again when you add it again.").arg(torrents));
        if (stopped == 0)
            QVERIFY(texts.stopped.isEmpty());
        else if (finished == 1)
            QCOMPARE(texts.stopped, QStringLiteral("It is a torrent that has stopped seeding (seed limit, paused or seeding off): it stays "
                                                   "stopped, and it is in the list again when you add it again."));
        else if (stopped == 1)
            QCOMPARE(texts.stopped, QStringLiteral("One of them is a torrent that has stopped seeding (seed limit, paused or seeding off): "
                                                   "it stays stopped, and it is in the list again when you add it again."));
        else
            QCOMPARE(texts.stopped, QStringLiteral("%1 of them are torrents that have stopped seeding (seed limit, paused or seeding "
                                                   "off): they stay stopped, and each is in the list again when you add it again.")
                                        .arg(stopped));
        QCOMPARE(texts.clearButton, QStringLiteral("Clear"));
        for (const QString &id : ids)   // Cancel: every row stays
            QVERIFY(!ts->transfer(id).id.isEmpty());
        // the dialog itself: Cancel is the default and has the focus; Enter and Esc leave the list as it is
        for (int key : {int(Qt::Key_Return), int(Qt::Key_Escape)}) {
            ClearCompleteDialog d(finished, torrents, stopped, m_app.mw);
            QVERIFY(d.cancelButton()->isDefault() && !d.clearButton()->isDefault());
            d.show();
            QVERIFY(QTest::qWaitForWindowExposed(&d));
            QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(d.cancelButton()));
            QTest::keyClick(&d, Qt::Key(key));
            QCOMPARE(d.result(), int(QDialog::Rejected));
        }
        // Clear: the finished rows go, the running one stays
        ClearCompleteDialog::s_execHook = [&](ClearCompleteDialog *) {
            ++asked;
            return int(QDialog::Accepted);
        };
        clearButton()->click();
        QCOMPARE(asked, 2);
        for (const QString &id : ids)
            QTRY_VERIFY(ts->transfer(id).id.isEmpty());
        QVERIFY(!ts->transfer(QStringLiteral("ccrun")).id.isEmpty());
        ClearCompleteDialog::s_execHook = nullptr;
        ts->removeDownload(QStringLiteral("ccrun"), FileRemoval::Keep);
        st->setValue(QString(keys::bt::SeedCompleted), seedWas.isValid() ? seedWas : QVariant(true));
    }

    void clearCompleteCounts()
    {
        TransferService *ts = m_app.core->transfers();
        int asked = 0;
        ClearTexts texts;
        ClearCompleteDialog::s_execHook = [&](ClearCompleteDialog *d) {
            ++asked;
            texts = d->texts();
            return int(QDialog::Rejected);
        };
        clearRows(0, 0, QStringLiteral("cn"));   // none finished: no question
        clearButton()->click();
        QCOMPARE(asked, 0);
        QVERIFY(!ts->transfer(QStringLiteral("cnrun")).id.isEmpty());
        // the filter hides one of two finished rows: both are counted (both leave the list)
        const QStringList ids = clearRows(2, 0, QStringLiteral("cf"));
        TransfersPage *tp = transfersPage();
        tp->filterRow()->edit()->setText(QStringLiteral("\"Clip 0\""));
        QTRY_VERIFY(tp->downloadList()->isRowHidden(viewRow(tp->downloadList(), ids.at(1)).row(), QModelIndex()) ||
                    !viewRow(tp->downloadList(), ids.at(1)).isValid());
        clearButton()->click();
        QCOMPARE(asked, 1);
        QCOMPARE(texts.question, QStringLiteral("Remove the 2 finished downloads from the list?"));
        for (const QString &id : ids)   // Cancel: both stay, the hidden one too
            QVERIFY(!ts->transfer(id).id.isEmpty());
        tp->filterRow()->edit()->clear();
        ClearCompleteDialog::s_execHook = nullptr;
        for (const QString &id : ids + QStringList{QStringLiteral("cnrun"), QStringLiteral("cfrun")})
            ts->removeDownload(id, FileRemoval::Keep);
    }

    void pictures()
    {
        const QString dir = qEnvironmentVariable("MX_EXIST_SHOTS");
        if (dir.isEmpty())
            QSKIP("MX_EXIST_SHOTS not set");
        QDir().mkpath(dir);
        const QString folder = QDir::toNativeSeparators(QStringLiteral("/home/sample/Downloads/Incoming"));
        auto *tm = themes::Manager::instance();
        for (const QString &theme : {QStringLiteral("classic"), QStringLiteral("modern-dark")}) {
            QString why;
            QVERIFY2(tm->choose(theme, &why), qPrintable(why));
            QTest::qWait(50);
            const auto grab = [&](QDialog *d, const QString &name) {
                d->show();
                QVERIFY(QTest::qWaitForWindowExposed(d));
                QTest::qWait(80);
                QVERIFY(d->grab().save(QDir(dir).filePath(QStringLiteral("%1-%2.png").arg(theme, name))));
                d->close();
            };
            {
                ExistingFilesDialog d(waitingRow(QStringLiteral("p1"), folder, 1), m_app.mw);
                grab(&d, QStringLiteral("exist-one"));
            }
            {
                TransferInfo t = waitingRow(QStringLiteral("p2"), folder, 7);
                t.existSameSize = 0;
                ExistingFilesDialog d(t, m_app.mw);
                grab(&d, QStringLiteral("exist-many"));
            }
            HereFile a;
            a.path = QStringLiteral("/home/sample/Downloads/Incoming/Sample Lecture Notes.pdf");
            a.name = QStringLiteral("Sample Lecture Notes.pdf");
            {
                AlreadyHereDialog d({a}, m_app.mw);
                grab(&d, QStringLiteral("here-one"));
            }
            HereFile b;
            b.path = QStringLiteral("/home/sample/Music/Sample Field Recording.flac");
            b.name = QStringLiteral("Sample Field Recording.flac");
            {
                AlreadyHereDialog d({a, b}, m_app.mw);
                grab(&d, QStringLiteral("here-many"));
            }
            {   // [clear-612]
                ClearCompleteDialog one(1, 0, 0, m_app.mw);
                grab(&one, QStringLiteral("clear-one"));
                ClearCompleteDialog many(150, 148, 0, m_app.mw);
                grab(&many, QStringLiteral("clear-many"));
            }
        }
        QString why;
        QVERIFY2(tm->choose(QStringLiteral("classic"), &why), qPrintable(why));
    }
};

QTEST_MAIN(TstExist)
#include "tst_exist.moc"

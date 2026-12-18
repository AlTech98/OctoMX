// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-5] issues #30, #31 and #29 on the Transfers page (demo core):
//  - #30 the filter of both lists: where it is (the buttons do not move, it fits at 1024 px), what it
//    filters (name, user, network, status), the summary line and the status bar say how many are shown,
//    Clear / Esc / Ctrl+F, Select All selects the shown rows only and an action after it acts on them only,
//    Clear Complete still acts on every row (also the hidden ones);
//  - #31 Pause / Resume of a finished torrent from the menu (one row and with others), shown at once;
//  - #29 a greyed Verify File explains itself in the status bar when the mouse comes onto it.
#include <QtGui/QContextMenuEvent>
#include <QtTest/QtTest>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>

#include "uib_helpers.h"
#include "ui/dialogs/exist_dialogs.h"   // [clear-612]
#include "ui/dialogs/remove_dialogs.h"
#include "ui/kit/list_view.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/text_filter.h"
#include "ui/kit/theme.h"
#include "ui/kit/widgets.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/transfers_page.h"

using namespace mx;
using namespace mx::ui;

namespace {
QAction *find(QMenu *m, const QString &text)
{
    if (!m)
        return nullptr;
    for (QAction *a : m->actions()) {
        if (a->text().remove(QLatin1Char('&')) == text)
            return a;
        if (a->menu())
            if (QAction *x = find(a->menu(), text))
                return x;
    }
    return nullptr;
}
} // namespace

class TstIss5 : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;

    TransfersPage *page() const { return m_app.mw->findChild<TransfersPage *>(); }
    MxListView *downs() const { return page()->downloadList(); }
    MxListView *ups() const { return page()->uploadList(); }
    QLineEdit *edit() const { return page()->filterRow()->edit(); }
    QString summary() const { return m_app.mw->findChild<StaticText *>(QStringLiteral("downloadSummary"))->text(); }
    QList<TransferInfo> downloads() const { return m_app.core->transfers()->downloads(); }
    TransferInfo byName(const QString &part) const
    {
        for (const TransferInfo &t : downloads())
            if (t.name.contains(part))
                return t;
        return {};
    }
    void setFilter(const QString &text)
    {
        edit()->setText(text);
        QTRY_VERIFY(!downs()->filterPending() && !ups()->filterPending());
    }
    // the top rows the list shows (MxListView::visibleRow starts at row 0 even when the filter hides it)
    QStringList shownNames(MxListView *l) const
    {
        QStringList out;
        for (int i = 0; i < l->model()->rowCount(); ++i)
            if (!l->isRowHidden(i, QModelIndex()))
                out << l->model()->index(i, 0).data().toString();
        return out;
    }
    QMenu *rightClick(MxListView *l, const QModelIndex &v)
    {
        uib::closeMenus();
        l->scrollTo(v);
        const QPoint p = l->visualRect(v.sibling(v.row(), 0)).center() + QPoint(20, 0);
        QTest::mousePress(l->viewport(), Qt::RightButton, Qt::NoModifier, p);
        QTest::mouseRelease(l->viewport(), Qt::RightButton, Qt::NoModifier, p);
        QContextMenuEvent ce(QContextMenuEvent::Mouse, p, l->viewport()->mapToGlobal(p));
        QApplication::sendEvent(l->viewport(), &ce);
        return uib::openMenu();
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        RemoveDownloadDialog::s_execHook = [](RemoveDownloadDialog *) { return int(RemoveDownloadDialog::Keep); };
        TransfersPage::s_askHook = [](const QString &, const QString &) { return int(QMessageBox::Yes); };
        m_app.start(m_dir.path() + QStringLiteral("/p"));
        m_app.mw->showPage(QStringLiteral("transfers"));
        QTest::qWait(50);
    }
    void cleanupTestCase()
    {
        m_app.stop();
        RemoveDownloadDialog::s_execHook = nullptr;
        TransfersPage::s_askHook = nullptr;
    }

    // #30: on the summary line under the downloads, right; the buttons stay where they were; all of it fits
    void filterPlace()
    {
        QWidget *half = m_app.mw->findChild<QWidget *>(QStringLiteral("downloadHalf"));
        FilterRow *row = page()->filterRow();
        QVERIFY(row && row->isVisible() && row->parentWidget() == half);
        QVERIFY(!edit()->toolTip().isEmpty() && !edit()->placeholderText().isEmpty());
        auto *clear = row->findChild<QPushButton *>(QStringLiteral("transfersFilterClear"));
        QVERIFY(clear && !clear->toolTip().isEmpty());
        const QRect r = row->geometry();
        QVERIFY2(r.right() < half->width() && r.left() > half->width() / 3, qPrintable(QStringLiteral("%1 in %2").arg(r.left()).arg(half->width())));
        QCOMPARE(r.bottom(), half->height() - 1);
        QWidget *sum = m_app.mw->findChild<StaticText *>(QStringLiteral("downloadSummary"));
        QVERIFY(sum->geometry().right() < r.left());
        QVERIFY(downs()->geometry().bottom() < r.top());
        // every button of the two rows at the top lies above the list, apart from each other, inside the page
        QList<QRect> boxes;
        for (QWidget *b : half->findChildren<QPushButton *>(QString(), Qt::FindDirectChildrenOnly))
            if (b->isVisible())
                boxes << b->geometry();
        QVERIFY(boxes.size() >= 12);
        for (int i = 0; i < boxes.size(); ++i) {
            QVERIFY(boxes[i].bottom() < downs()->geometry().top() && boxes[i].left() >= 0 && boxes[i].right() < half->width());
            for (int j = i + 1; j < boxes.size(); ++j)
                QVERIFY(!boxes[i].intersects(boxes[j]));
        }
        // the edit field and its Clear button fit, the field is wide enough to type in
        QVERIFY(edit()->width() >= 100);
        QVERIFY(clear->geometry().right() < row->width());
        const QString shot = qEnvironmentVariable("MX_ISS5_SHOT");
        if (!shot.isEmpty()) {
            setFilter(QStringLiteral("Bunny"));
            m_app.mw->grab().save(shot);
            setFilter(QString());
        }
    }

    void filterRows()
    {
        const int allDown = downs()->filterTotal(), allUp = ups()->filterTotal();
        QVERIFY(allDown > 5 && allUp > 3);
        setFilter(QStringLiteral("Bunny"));
        qInfo("shown: %s / %s", qPrintable(shownNames(downs()).join(QStringLiteral(" | "))), qPrintable(shownNames(ups()).join(QStringLiteral(" | "))));
        QCOMPARE(shownNames(downs()), QStringList{QStringLiteral("Big Buck Bunny 1080p.mkv")});
        qInfo("shown: %s / %s", qPrintable(shownNames(downs()).join(QStringLiteral(" | "))), qPrintable(shownNames(ups()).join(QStringLiteral(" | "))));
        QCOMPARE(shownNames(ups()), QStringList{QStringLiteral("Big Buck Bunny 1080p.mkv")});
        // [flaky-1] the summary line follows a 500 ms timer started when the filter changed: waited for, not 600 ms
        QTRY_VERIFY2_WITH_TIMEOUT(summary().startsWith(QStringLiteral("1 of %1 downloads shown; ").arg(allDown)), qPrintable(summary()), 5000);
        QTRY_VERIFY2_WITH_TIMEOUT(page()->statusFields().first().startsWith(QStringLiteral("1 of %1 uploads shown; ").arg(allUp)),
                                  qPrintable(page()->statusFields().first()), 5000);
        // the status column too, and an excluded word
        setFilter(QStringLiteral("complete"));
        QVERIFY(shownNames(downs()).contains(QStringLiteral("Big Buck Bunny 1080p.mkv")));
        setFilter(QStringLiteral("-debian"));
        QCOMPARE(shownNames(downs()).size(), allDown - 1);
        QVERIFY(!shownNames(downs()).contains(QStringLiteral("debian-13.2.0-amd64-DVD-1.iso")));
        // Clear empties it, Esc too, Ctrl+F comes to it
        page()->filterRow()->findChild<QPushButton *>(QStringLiteral("transfersFilterClear"))->click();
        QTRY_VERIFY(!downs()->filterPending());
        QCOMPARE(shownNames(downs()).size(), allDown);
        QTRY_VERIFY2_WITH_TIMEOUT(!summary().contains(QStringLiteral(" shown")), qPrintable(summary()), 5000);
        setFilter(QStringLiteral("Bunny"));
        edit()->setFocus();
        QTest::keyClick(edit(), Qt::Key_Escape);
        QTRY_VERIFY(edit()->text().isEmpty());
        QTRY_COMPARE(shownNames(ups()).size(), allUp);
        downs()->setFocus();
        QTest::keyClick(downs(), Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(edit()->hasFocus());
        ups()->setFocus();   // from the uploads list too
        QTRY_VERIFY(!edit()->hasFocus());
        QTest::keyClick(ups(), Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(edit()->hasFocus());
    }

    // #30: Select All with a filter selects the shown rows; what is chosen then acts on them only;
    // Clear Complete (a button for all rows) is not limited by the filter
    void selectAllActsOnShownRows()
    {
        const TransferInfo hidden = byName(QStringLiteral("debian-13.2.0"));
        const int allUpsBefore = int(m_app.core->transfers()->uploads().size());
        QVERIFY(!hidden.id.isEmpty());
        QCOMPARE(hidden.priority, 0);
        setFilter(QStringLiteral("-debian"));
        downs()->collapseAll();
        downs()->setFocus();
        QTest::keyClick(downs(), Qt::Key_A, Qt::ControlModifier);
        const int shown = int(shownNames(downs()).size());
        QCOMPARE(downs()->selectionModel()->selectedRows(0).size(), shown);
        QModelIndex first;
        for (int i = 0; i < downs()->model()->rowCount() && !first.isValid(); ++i)
            if (!downs()->isRowHidden(i, QModelIndex()))
                first = downs()->model()->index(i, 0);
        QMenu *m = rightClick(downs(), first);
        QAction *high = find(m, QStringLiteral("High"));
        QVERIFY(high);
        QCOMPARE(high->property(selmenu::kTargets).toStringList().size(), shown);
        QVERIFY(!high->property(selmenu::kTargets).toStringList().contains(hidden.id));
        high->trigger();
        uib::closeMenus();
        for (const TransferInfo &t : downloads())
            QCOMPARE(t.priority, t.id == hidden.id ? 0 : 1);
        // the Clear button: the shown selected rows go, the hidden one stays
        QTest::keyClick(downs(), Qt::Key_A, Qt::ControlModifier);
        m_app.mw->findChild<QPushButton *>(QStringLiteral("dlClear"))->click();
        QTRY_COMPARE(downloads().size(), 1);
        QCOMPARE(m_app.core->transfers()->uploads().size(), allUpsBefore);   // the filter of the downloads did not touch them
        QCOMPARE(downloads().first().id, hidden.id);
        setFilter(QString());
    }

};

class TstIss5Pause : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    TransfersPage *page() const { return m_app.mw->findChild<TransfersPage *>(); }
    MxListView *downs() const { return page()->downloadList(); }
    TransferInfo bunny() const
    {
        for (const TransferInfo &t : m_app.core->transfers()->downloads())
            if (t.name == QLatin1String("Big Buck Bunny 1080p.mkv"))
                return t;
        return {};
    }
    QModelIndex rowOf(const QString &name) const
    {
        for (int i = 0; i < downs()->model()->rowCount(); ++i)
            if (downs()->model()->index(i, 0).data().toString().startsWith(name))   // "  [F+L]" may follow
                return downs()->model()->index(i, 0);
        return {};
    }
    QMenu *menuOn(const QModelIndex &v)
    {
        uib::closeMenus();
        const QPoint p = downs()->visualRect(v.sibling(v.row(), 0)).center() + QPoint(20, 0);
        QTest::mousePress(downs()->viewport(), Qt::RightButton, Qt::NoModifier, p);
        QTest::mouseRelease(downs()->viewport(), Qt::RightButton, Qt::NoModifier, p);
        QContextMenuEvent ce(QContextMenuEvent::Mouse, p, downs()->viewport()->mapToGlobal(p));
        QApplication::sendEvent(downs()->viewport(), &ce);
        return uib::openMenu();
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_app.start(m_dir.path() + QStringLiteral("/p"));
        m_app.mw->showPage(QStringLiteral("transfers"));
        downs()->collapseAll();
        QTest::qWait(50);
    }
    void cleanupTestCase() { m_app.stop(); }

    // #31: the reporter's case, one finished torrent: Pause is there and works, the row says so at once
    void pauseFinishedTorrent()
    {
        QCOMPARE(bunny().sharing, 1);
        QMenu *m = menuOn(rowOf(bunny().name));
        QAction *p = find(m, QStringLiteral("Pause"));
        QVERIFY(p && p->isEnabled());
        QCOMPARE(p->property(selmenu::kTargets).toStringList(), QStringList{bunny().id});
        QVERIFY(!find(m, QStringLiteral("Resume")));
        p->trigger();
        uib::closeMenus();
        QCOMPARE(bunny().sharing, 0);
        QCOMPARE(bunny().state, TransferState::Completed);
        const QModelIndex row = rowOf(bunny().name);
        QCOMPARE(row.sibling(row.row(), transfers::DStatus).data().toString(), QStringLiteral("Complete, paused"));
        m = menuOn(rowOf(bunny().name));
        QAction *r = find(m, QStringLiteral("Resume"));
        QVERIFY(r && r->isEnabled());
        QAction *p2 = find(m, QStringLiteral("Pause"));
        QVERIFY(!p2);   // nothing else to pause in this selection
        r->trigger();
        uib::closeMenus();
        QCOMPARE(bunny().sharing, 1);
    }

    // #31: a finished torrent and a running download together: Pause pauses both, Resume resumes both
    void mixedSelection()
    {
        TransferInfo deb;
        for (const TransferInfo &t : m_app.core->transfers()->downloads())
            if (t.name.startsWith(QLatin1String("debian-13.2.0")))
                deb = t;
        QVERIFY(!deb.id.isEmpty() && deb.state == TransferState::Transferring);
        downs()->clearSelection();
        const QModelIndex a = rowOf(bunny().name), b = rowOf(deb.name);
        QVERIFY(a.isValid() && b.isValid());
        QTest::mouseClick(downs()->viewport(), Qt::LeftButton, Qt::NoModifier, downs()->visualRect(a).center());
        QTest::mouseClick(downs()->viewport(), Qt::LeftButton, Qt::ControlModifier, downs()->visualRect(b).center());
        QCOMPARE(downs()->selectionModel()->selectedRows(0).size(), 2);
        QMenu *m = menuOn(a);
        QAction *p = find(m, QStringLiteral("Pause"));
        QVERIFY(p && p->isEnabled());
        QStringList t = p->property(selmenu::kTargets).toStringList();
        t.sort();
        qInfo("pause targets: %s; selected %d; deb %s state %d", qPrintable(t.join(QLatin1Char(','))), int(downs()->selectionModel()->selectedRows(0).size()),
              qPrintable(deb.id), int(m_app.core->transfers()->transfer(deb.id).state));
        QStringList want{bunny().id, deb.id};
        want.sort();
        QCOMPARE(t, want);
        p->trigger();
        uib::closeMenus();
        QCOMPARE(bunny().sharing, 0);
        QCOMPARE(m_app.core->transfers()->transfer(deb.id).state, TransferState::Paused);
        m = menuOn(rowOf(bunny().name));
        QAction *r = find(m, QStringLiteral("Resume"));
        QVERIFY(r);
        t = r->property(selmenu::kTargets).toStringList();
        t.sort();
        qInfo("resume targets: %s; selected %d", qPrintable(t.join(QLatin1Char(','))), int(downs()->selectionModel()->selectedRows(0).size()));
        QCOMPARE(t, want);
        r->trigger();
        uib::closeMenus();
        QCOMPARE(bunny().sharing, 1);
        QVERIFY(m_app.core->transfers()->transfer(deb.id).state != TransferState::Paused);
    }

    // #31: Pause All of the empty area includes the finished torrent (as qBittorrent), Resume All too
    void pauseAllIncludesSeeds()
    {
        downs()->clearSelection();
        page()->showDownloadMenu(QModelIndex(), downs()->viewport()->mapToGlobal(QPoint(5, 5)));
        QMenu *m = uib::openMenu();
        QAction *pa = find(m, QStringLiteral("Pause All"));
        QVERIFY(pa);
        QVERIFY2(pa->toolTip().contains(QStringLiteral("seeding")), qPrintable(pa->toolTip()));
        pa->trigger();
        uib::closeMenus();
        QCOMPARE(bunny().sharing, 0);
        page()->showDownloadMenu(QModelIndex(), downs()->viewport()->mapToGlobal(QPoint(5, 5)));
        find(uib::openMenu(), QStringLiteral("Resume All"))->trigger();
        uib::closeMenus();
        QCOMPARE(bunny().sharing, 1);
    }

    // #29: a greyed Verify File says why in the status bar when the mouse comes onto it (no wait for the tool tip)
    void greyedVerifyExplainsItself()
    {
        QVERIFY(m_app.core->transfers()->verifyDownload(bunny().id));   // being verified now: Verify File is greyed
        QMenu *m = menuOn(rowOf(bunny().name));
        QAction *v = find(m, QStringLiteral("Verify File"));
        QVERIFY(v && !v->isEnabled());
        QVERIFY2(v->toolTip().contains(QStringLiteral("Cannot be verified now: It is being verified now.")), qPrintable(v->toolTip()));
        m_app.mw->showNotice(QString());
        QTest::mouseMove(m, m->actionGeometry(find(m, QStringLiteral("Copy Name"))).center());
        QTest::mouseMove(m, m->actionGeometry(v).center());
        QTRY_VERIFY2(m_app.mw->notice().contains(QStringLiteral("Cannot be verified now: It is being verified now.")), qPrintable(m_app.mw->notice()));
        uib::closeMenus();
    }

    // #30: Clear Complete is a button for all rows: a finished download the filter hides goes too
    void clearCompleteIsNotFiltered()
    {
        QTRY_COMPARE(bunny().state, TransferState::Completed);   // the verify above is over
        page()->filterRow()->edit()->setText(QStringLiteral("debian"));
        QTRY_VERIFY(!downs()->filterPending());
        QVERIFY(downs()->isRowHidden(rowOf(bunny().name).row(), QModelIndex()));
        int asked = 0;   // [clear-612] the question counts the hidden row too, and the answer clears it
        ClearCompleteDialog::s_execHook = [&](ClearCompleteDialog *) {
            ++asked;
            return int(QDialog::Accepted);
        };
        m_app.mw->findChild<QPushButton *>(QStringLiteral("dlClearComplete"))->click();
        ClearCompleteDialog::s_execHook = nullptr;
        QCOMPARE(asked, 1);
        QTRY_VERIFY(bunny().id.isEmpty());
        page()->filterRow()->edit()->clear();
    }
};

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    installClassicLook(&app);   // the real program's style: a greyed menu entry is never highlighted
    int rc = 0;
    {
        TstIss5 t;
        rc |= QTest::qExec(&t, argc, argv);
    }
    {
        TstIss5Pause t;
        rc |= QTest::qExec(&t, argc, argv);
    }
    return rc;
}

#include "tst_iss5.moc"

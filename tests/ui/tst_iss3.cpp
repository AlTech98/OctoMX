// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-3] issue #28: the right-click menu acts on every selected row. For every list with a multiple
// selection: rows selected with Select All (Ctrl+A) and with a Shift range, a real right click (press,
// release, the context menu event) on a selected row; the selection stays, and every entry of the menu
// (walked, submenus too, so an entry added later without the rule fails) either acts on the selected
// rows (its recorded targets are part of them, and the entries that act on all of them name all of
// them), or is greyed (one-row entries, with the tool tip that says so), or is about the list itself.
// Then the entries are chosen and their effect is checked on the demo core: Pause / Resume, Priority,
// AFS, the order flags, Copy Name, Cancel / Clear / Delete File after Select All with an expanded
// download (the downloads go, one question with the number), Change Destination (one chooser for all),
// Edit Trackers of three torrents with different trackers (the reporter's case), the uploads, and the
// other lists. A state chosen shows at once in the next menu; a refused one stays as it was.
#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>
#include <QtGui/QClipboard>
#include <QtGui/QContextMenuEvent>
#include <QtTest/QtTest>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QApplication>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPlainTextEdit>

#include "uib_helpers.h"
#include "mx/settings_keys.h"
#include "mx/trackers.h"
#include "ui/dialogs/browse_window.h"
#include "ui/dialogs/remove_dialogs.h"
#include "ui/dialogs/trackers_dialog.h"
#include "ui/dialogs/user_windows.h"
#include "ui/kit/list_view.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/widgets.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/chat_page.h"
#include "ui/pages/transfers_page.h"

using namespace mx;
using namespace mx::ui;

namespace {

QString plain(const QAction *a) { return a->text().remove(QLatin1Char('&')); }

QAction *find(QMenu *m, const QString &text)
{
    if (!m)
        return nullptr;
    for (QAction *a : m->actions()) {
        if (plain(a) == text)
            return a;
        if (a->menu())
            if (QAction *x = find(a->menu(), text))
                return x;
    }
    return nullptr;
}

// the rule, entry by entry (submenus too); returns the problems
QStringList walk(QMenu *m, const QSet<QString> &selected, int selectedRows, const QString &path = QString())
{
    QStringList bad;
    for (QAction *a : m->actions()) {
        if (a->isSeparator() || !a->isVisible())
            continue;
        const QString name = path + plain(a);
        if (a->menu()) {
            if (a->isEnabled())
                bad << walk(a->menu(), selected, selectedRows, name + QStringLiteral(" > "));
            continue;
        }
        const bool oneRow = a->property(selmenu::kOneRow).toBool();
        if (oneRow && selectedRows > 1) {
            if (a->isEnabled())
                bad << name + QStringLiteral(": a one-row entry is not greyed with several rows selected");
            else if (!a->toolTip().contains(QStringLiteral("one item at a time")))
                bad << name + QStringLiteral(": greyed without the tool tip that says why");
            continue;
        }
        if (!a->isEnabled() || oneRow || a->property(selmenu::kNotRows).toBool())
            continue;
        const QVariant v = a->property(selmenu::kTargets);
        if (!v.isValid()) {
            bad << name + QStringLiteral(": enabled, but says nothing about the rows it acts on");
            continue;
        }
        const QStringList t = v.toStringList();
        if (t.isEmpty())
            bad << name + QStringLiteral(": enabled with no row to act on");
        for (const QString &k : t)
            if (!selected.contains(k))
                bad << name + QStringLiteral(": acts on a row that is not selected (%1)").arg(k);
    }
    return bad;
}

QSet<QString> targetsOf(QAction *a)
{
    const QStringList l = a ? a->property(selmenu::kTargets).toStringList() : QStringList();
    return QSet<QString>(l.cbegin(), l.cend());
}

} // namespace

class TstIss3 : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;
    QStringList m_removeQuestions;
    QStringList m_messages;
    int m_dirAsked = 0;
    QString m_dirStart;

    TransfersPage *page() const { return m_app.mw->findChild<TransfersPage *>(); }
    MxListView *list(const char *name) const { return m_app.mw->findChild<MxListView *>(QLatin1String(name)); }
    template <typename T> MxListView *listIn(T *w, const char *name) const { return w->template findChild<MxListView *>(QLatin1String(name)); }

    // a real right click on a visible row: press, release, the context menu event
    QMenu *rightClick(MxListView *l, const QModelIndex &vIn)
    {
        const QPersistentModelIndex pv(vIn);   // the rows may be sorted again while the old menu closes
        uib::closeMenus();
        if (!pv.isValid())
            return nullptr;
        const QModelIndex v = pv;
        l->scrollTo(v);
        const QPoint p = l->visualRect(v.sibling(v.row(), 0)).center() + QPoint(20, 0);
        QTest::mousePress(l->viewport(), Qt::RightButton, Qt::NoModifier, p);
        QTest::mouseRelease(l->viewport(), Qt::RightButton, Qt::NoModifier, p);
        QContextMenuEvent ce(QContextMenuEvent::Mouse, p, l->viewport()->mapToGlobal(p));
        QApplication::sendEvent(l->viewport(), &ce);
        return uib::openMenu();
    }
    void selectAll(MxListView *l)
    {
        l->setFocus();
        QTest::keyClick(l, Qt::Key_A, Qt::ControlModifier);
    }
    void shiftRange(MxListView *l, int from, int to)
    {
        const QModelIndex a = l->visibleRow(from), b = l->visibleRow(to);
        QTest::mouseClick(l->viewport(), Qt::LeftButton, Qt::NoModifier, l->visualRect(a).center());
        QTest::mouseClick(l->viewport(), Qt::LeftButton, Qt::ShiftModifier, l->visualRect(b).center());
    }
    QStringList selectedTexts(MxListView *l) const
    {
        QStringList out;
        for (const QModelIndex &i : l->selectionModel()->selectedRows(0))
            out << i.data().toString();
        out.sort();
        return out;
    }
    // the menu of a right click on visible row `row` (selected): the selection is kept, the rule holds,
    // and `allEntry` names all `count` selected rows; returns the menu
    QMenu *checkMenu(MxListView *l, int row, const QString &allEntry, int count)
    {
        uib::closeMenus();
        const QStringList before = selectedTexts(l);
        const QModelIndex v = l->visibleRow(row);
        if (!l->selectionModel()->isSelected(v.sibling(v.row(), 0))) {
            qWarning("row %d is not selected", row);
            return nullptr;
        }
        QMenu *m = rightClick(l, v);
        if (!m) {
            qWarning("no menu");
            return nullptr;
        }
        const QStringList after = selectedTexts(l);
        if (after != before) {
            qWarning("%s: the right click changed the selection from %d to %d rows", qPrintable(l->objectName()), int(before.size()), int(after.size()));
            return nullptr;
        }
        QAction *all = find(m, allEntry);
        const QSet<QString> sel = targetsOf(all);
        if (sel.size() != count) {
            qWarning("%s: \"%s\" acts on %d rows, %d are selected", qPrintable(l->objectName()), qPrintable(allEntry), int(sel.size()), count);
            return nullptr;
        }
        const QStringList bad = walk(m, sel, count);
        if (!bad.isEmpty()) {
            qWarning("%s: %s", qPrintable(l->objectName()), qPrintable(bad.join(QStringLiteral("; "))));
            return nullptr;
        }
        return m;
    }
    int fileRowsSelected(MxListView *l) const
    {
        int n = 0;
        for (const QModelIndex &i : l->selectionModel()->selectedRows(0))
            n += i.parent().isValid() ? 0 : 1;
        return n;
    }
    QList<TransferInfo> downloads() const { return m_app.core->transfers()->downloads(); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        RemoveDownloadDialog::s_execHook = [this](RemoveDownloadDialog *d) {
            m_removeQuestions << d->texts().question;
            return int(RemoveDownloadDialog::Keep);
        };
        TransfersPage::s_messageHook = [this](const QString &why) { m_messages << why; };
        TransfersPage::s_askHook = [](const QString &, const QString &) { return int(QMessageBox::Yes); };
        TransfersPage::s_dirHook = [this](QWidget *, const QString &start) {
            ++m_dirAsked;
            m_dirStart = start;
            return m_dir.path() + QStringLiteral("/elsewhere");
        };
        s_privateTrackersHook = [](const QString &) { return int(QMessageBox::Yes); };
        m_app.start(m_dir.path() + QStringLiteral("/p"));
        m_app.core->settings()->setValue(QStringLiteral("ui/hotlistConfirmRemove"), false);
    }
    void cleanupTestCase()
    {
        m_app.stop();
        RemoveDownloadDialog::s_execHook = nullptr;
        TransfersPage::s_messageHook = nullptr;
        TransfersPage::s_askHook = nullptr;
        TransfersPage::s_dirHook = nullptr;
        s_privateTrackersHook = nullptr;
    }

    // the cause: a right click on a selected row cleared the selection to that row
    void rightClickKeepsSelection()
    {
        m_app.mw->showPage(QStringLiteral("transfers"));
        MxListView *l = list("downloadList");
        l->collapseAll();
        selectAll(l);
        const int n = l->selectionModel()->selectedRows(0).size();
        QVERIFY(n > 3);
        QVERIFY(rightClick(l, l->visibleRow(2)));
        QCOMPARE(l->selectionModel()->selectedRows(0).size(), n);
        QCOMPARE(l->currentIndex().row(), l->visibleRow(2).row());
        // a row outside the selection is selected alone first
        shiftRange(l, 0, 2);
        QVERIFY(rightClick(l, l->visibleRow(5)));
        QCOMPARE(l->selectionModel()->selectedRows(0).size(), 1);
        QVERIFY(l->selectionModel()->isSelected(l->visibleRow(5)));
        uib::closeMenus();
    }

    void downloadMenuRule()
    {
        MxListView *l = list("downloadList");
        l->collapseAll();
        selectAll(l);
        QVERIFY(checkMenu(l, 3, QStringLiteral("Copy Name"), fileRowsSelected(l)));
        shiftRange(l, 1, 4);
        QVERIFY(checkMenu(l, 2, QStringLiteral("Copy Name"), 4));
        // expanded rows: the downloads count, also when the right click is on a source row
        l->expandAll();
        selectAll(l);
        int sourceRow = -1;
        for (int i = 0; i < l->visibleRowCount() && sourceRow < 0; ++i)
            if (l->visibleRow(i).parent().isValid())
                sourceRow = i;
        QVERIFY(sourceRow > 0);
        QMenu *m = checkMenu(l, sourceRow, QStringLiteral("Copy Name"), fileRowsSelected(l));
        QVERIFY(m);
        QVERIFY(find(m, QStringLiteral("Edit Trackers...")));   // the download menu, not the source menu
        uib::closeMenus();
        l->collapseAll();
    }

    void sourceMenuRule()
    {
        MxListView *l = list("downloadList");
        l->expandAll();
        l->clearSelection();
        QList<QModelIndex> src;
        for (int i = 0; i < l->visibleRowCount(); ++i)
            if (l->visibleRow(i).parent().isValid())
                src << l->visibleRow(i);
        QVERIFY(src.size() >= 3);
        for (int k = 0; k < 3; ++k)
            l->selectionModel()->select(src.at(k), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        int row = -1;
        for (int i = 0; i < l->visibleRowCount(); ++i)
            if (l->visibleRow(i) == src.at(1))
                row = i;
        QMenu *m = rightClick(l, l->visibleRow(row));
        QVERIFY(m);
        QCOMPARE(l->selectionModel()->selectedRows(0).size(), 3);
        QVERIFY(find(m, QStringLiteral("Bandwidth Priority")));
        QStringList bad;
        QSet<QString> all;
        for (QAction *a : m->actions())
            for (const QString &k : a->property(selmenu::kTargets).toStringList())
                all.insert(k);
        bad = walk(m, all, 3);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; "))));
        uib::closeMenus();
        l->collapseAll();
    }

    void downloadEntriesActOnAll()
    {
        MxListView *l = list("downloadList");
        l->collapseAll();
        selectAll(l);
        auto choose = [&](const QString &entry) {
            QMenu *m = rightClick(l, l->visibleRow(1));
            QAction *a = find(m, entry);
            if (!a || !a->isEnabled()) {
                qWarning("no enabled entry %s", qPrintable(entry));
                return QSet<QString>();
            }
            const QSet<QString> t = targetsOf(a);
            a->trigger();
            uib::closeMenus();
            return t;
        };
        // Priority > High: every selected download
        QSet<QString> t = choose(QStringLiteral("High"));
        QCOMPARE(t.size(), fileRowsSelected(l));
        for (const TransferInfo &x : downloads())
            if (t.contains(x.id))
                QCOMPARE(x.priority, 1);
        // the mark shows "all of them" at once
        QMenu *m = rightClick(l, l->visibleRow(4));
        QVERIFY(find(m, QStringLiteral("High"))->isChecked());
        uib::closeMenus();
        // Pause: every running one, [iss-5] and the finished torrent that seeds (it stops seeding, stays
        // Complete); then Resume is offered for them
        t = choose(QStringLiteral("Pause"));
        QVERIFY(t.size() >= 2);
        int seeds = 0;
        for (const TransferInfo &x : downloads())
            if (t.contains(x.id)) {
                if (x.state == TransferState::Completed) {
                    ++seeds;
                    QCOMPARE(x.sharing, 0);
                    QCOMPARE(x.statusText, QStringLiteral("Complete, paused"));
                } else {
                    QCOMPARE(x.state, TransferState::Paused);
                }
            }
        QCOMPARE(seeds, 1);
        t = choose(QStringLiteral("Resume"));
        QVERIFY(t.size() >= 2);
        for (const TransferInfo &x : downloads())
            if (t.contains(x.id)) {
                QVERIFY(x.state != TransferState::Paused);
                QVERIFY(x.sharing != 0);
            }
        // AFS > Every 25 min
        t = choose(QStringLiteral("Every 25 min"));
        for (const TransferInfo &x : downloads())
            if (t.contains(x.id))
                QCOMPARE(x.autoFindSourcesMin, 25);
        // Copy Name: all, one per line
        t = choose(QStringLiteral("Copy Name"));
        QCOMPARE(QGuiApplication::clipboard()->text().split(QLatin1Char('\n')).size(), fileRowsSelected(l));
    }

    // the owner's "download first part": chosen for all, shown at once, a second quick choice switches back once
    void orderFlagsAtOnce()
    {
        MxListView *l = list("downloadList");
        l->collapseAll();
        shiftRange(l, 0, 3);
        QList<bool> seen;
        const QMetaObject::Connection c = connect(m_app.core->transfers(), &TransferService::transferChanged, this, [&](const TransferInfo &x) {
            if (x.id == m_app.core->transfers()->downloads().value(0).id && (seen.isEmpty() || seen.last() != x.firstLastFirst))
                seen << x.firstLastFirst;
        });
        QMenu *m = rightClick(l, l->visibleRow(1));
        QAction *fl = find(m, QStringLiteral("Download First And Last Pieces First"));
        QVERIFY(fl && fl->isEnabled());
        const bool was = fl->isChecked();
        const QSet<QString> t = targetsOf(fl);
        fl->trigger();
        uib::closeMenus();
        // no wait: the next menu shows it
        m = rightClick(l, l->visibleRow(2));
        fl = find(m, QStringLiteral("Download First And Last Pieces First"));
        QCOMPARE(fl->isChecked(), !was);
        for (const TransferInfo &x : downloads())
            if (t.contains(x.id))
                QCOMPARE(x.firstLastFirst, !was);
        fl->trigger();
        uib::closeMenus();
        disconnect(c);
        QCOMPARE(seen, (QList<bool>{!was, was}));
        for (const TransferInfo &x : downloads())
            if (t.contains(x.id))
                QCOMPARE(x.firstLastFirst, was);
    }

    // Edit Trackers with three torrents that have different trackers (the reporter's case)
    void editTrackersOfSeveralTorrents()
    {
        TransferService *ts = m_app.core->transfers();
        QStringList ids;
        for (const TransferInfo &x : downloads())
            if (!x.hashes.btih.isEmpty() && ids.size() < 3)
                ids << x.id;
        QCOMPARE(ids.size(), 3);
        // different lists: A has t1 t2 | t3, B has t1 | t3, C has t4
        QHash<QString, TorrentTrackers> got;
        const QMetaObject::Connection c = connect(ts, &TransferService::downloadTrackers, this,
                                                  [&](const QString &id, const TorrentTrackers &t) { got.insert(id, t); });
        auto fetch = [&](const QString &id) {
            got.remove(id);
            ts->requestTrackers(id);
            QTRY_VERIFY(got.contains(id));
        };
        auto setList = [&](const QString &id, const QList<Tracker> &list) {
            fetch(id);
            ts->editTrackers(id, trackerEdit(got.value(id), list, true));
        };
        const QString t1 = QStringLiteral("udp://t1.example.org:1337/announce"), t2 = QStringLiteral("https://t2.example.net/announce"),
                      t3 = QStringLiteral("udp://t3.example.com:6969/announce"), t4 = QStringLiteral("http://t4.example.net:8080/announce");
        setList(ids[0], {Tracker(t1, 0), Tracker(t2, 0), Tracker(t3, 1)});
        setList(ids[1], {Tracker(t1, 0), Tracker(t3, 1)});
        setList(ids[2], {Tracker(t4, 0)});
        auto listOf = [&](const QString &id) {
            fetch(id);
            QStringList out;
            for (const Tracker &t : got.value(id).list)
                out << QStringLiteral("%1@%2").arg(t.url).arg(t.tier);
            return out;
        };
        MxListView *l = list("downloadList");
        l->collapseAll();
        l->clearSelection();
        for (int i = 0; i < l->visibleRowCount(); ++i) {
            const QModelIndex v = l->visibleRow(i);
            const TransferInfo x = page()->downloadModel()->transferFor(l->mapToSource(v));
            if (ids.contains(x.id) || x.hashes.btih.isEmpty())   // the three and the rows that are no torrents
                l->selectionModel()->select(v, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
        int skipped = 0, row = -1;
        for (const QModelIndex &i : l->selectionModel()->selectedRows(0)) {
            const TransferInfo x = page()->downloadModel()->transferFor(l->mapToSource(i));
            skipped += x.hashes.btih.isEmpty() ? 1 : 0;
            if (x.id == ids[1])
                for (int k = 0; k < l->visibleRowCount(); ++k)
                    if (l->visibleRow(k) == i)
                        row = k;
        }
        QVERIFY(skipped > 0 && row >= 0);
        auto open = [&]() -> QDialog * {
            QMenu *m = rightClick(l, l->visibleRow(row));
            QAction *a = m ? m->findChild<QAction *>(QStringLiteral("actEditTrackers")) : nullptr;
            if (!a || !a->isEnabled() || targetsOf(a) != QSet<QString>(ids.cbegin(), ids.cend()))
                return nullptr;
            a->trigger();
            uib::closeMenus();
            QDialog *d = nullptr;
            const bool ok = QTest::qWaitFor([&] {
                const QList<QDialog *> all = m_app.mw->findChildren<QDialog *>(QStringLiteral("editManyTrackers"));
                d = all.isEmpty() ? nullptr : all.last();
                auto *p = d ? d->findChild<MxListView *>(QStringLiteral("trackersPreview")) : nullptr;
                return p && p->model()->rowCount() == 3;
            }, 10000);
            return ok ? d : nullptr;
        };
        // one window for the three, it says how many and how many rows were skipped
        QDialog *d = open();
        QVERIFY(d);
        QCOMPARE(m_app.mw->findChildren<QDialog *>(QStringLiteral("editManyTrackers")).size(), 1);
        auto *headLabel = d->findChild<StaticText *>(QStringLiteral("trackersHead"));
        QVERIFY(headLabel);
        const QString head = headLabel->text();
        QVERIFY2(head.contains(QStringLiteral("3 torrents")) && head.contains(QString::number(skipped)), qPrintable(head));
        // the union, each with "in n of 3"
        auto *known = d->findChild<MxListView *>(QStringLiteral("knownTrackers"));
        QHash<QString, QString> counts;
        for (int r = 0; r < known->model()->rowCount(); ++r)
            counts.insert(known->model()->index(r, 0).data().toString(), known->model()->index(r, 1).data().toString());
        QCOMPARE(counts.value(t1), QStringLiteral("2 of 3"));
        QCOMPARE(counts.value(t4), QStringLiteral("1 of 3"));
        QCOMPARE(counts.size(), 4);
        // add one: all three have it, the others untouched (tiers too)
        const QString fresh = QStringLiteral("udp://fresh.example.org:1337/announce");
        d->findChild<QPlainTextEdit *>(QStringLiteral("trackerText"))->setPlainText(fresh);
        d->findChild<QAbstractButton *>(QStringLiteral("dlgOk"))->click();
        QTRY_VERIFY(m_app.mw->findChildren<QDialog *>(QStringLiteral("editManyTrackers")).isEmpty());
        QCOMPARE(listOf(ids[0]), (QStringList{t1 + QStringLiteral("@0"), t2 + QStringLiteral("@0"), t3 + QStringLiteral("@1"), fresh + QStringLiteral("@2")}));
        QCOMPARE(listOf(ids[1]), (QStringList{t1 + QStringLiteral("@0"), t3 + QStringLiteral("@1"), fresh + QStringLiteral("@2")}));
        QCOMPARE(listOf(ids[2]), (QStringList{t4 + QStringLiteral("@0"), fresh + QStringLiteral("@1")}));
        // remove t3 (two have it): gone from both, the third unchanged
        d = open();
        QVERIFY(d);
        d->findChild<QAbstractButton *>(QStringLiteral("trackersRemove"))->click();
        known = d->findChild<MxListView *>(QStringLiteral("knownTrackers"));
        for (int r = 0; r < known->model()->rowCount(); ++r)
            if (known->model()->index(r, 0).data().toString() == t3)
                known->selectionModel()->select(known->model()->index(r, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        d->findChild<QAbstractButton *>(QStringLiteral("dlgOk"))->click();
        QTRY_VERIFY(m_app.mw->findChildren<QDialog *>(QStringLiteral("editManyTrackers")).isEmpty());
        QCOMPARE(listOf(ids[0]), (QStringList{t1 + QStringLiteral("@0"), t2 + QStringLiteral("@0"), fresh + QStringLiteral("@1")}));
        QCOMPARE(listOf(ids[1]), (QStringList{t1 + QStringLiteral("@0"), fresh + QStringLiteral("@1")}));
        QCOMPARE(listOf(ids[2]), (QStringList{t4 + QStringLiteral("@0"), fresh + QStringLiteral("@1")}));
        // replace t1 (two have it), in its place and tier
        d = open();
        QVERIFY(d);
        d->findChild<QAbstractButton *>(QStringLiteral("trackersReplace"))->click();
        auto *old = d->findChild<QComboBox *>(QStringLiteral("oldTracker"));
        old->setCurrentIndex(old->findText(t1));
        const QString moved = QStringLiteral("udp://moved.example.org:1337/announce");
        d->findChild<QLineEdit *>(QStringLiteral("trackerAddress"))->setText(moved);
        d->findChild<QAbstractButton *>(QStringLiteral("dlgOk"))->click();
        QTRY_VERIFY(m_app.mw->findChildren<QDialog *>(QStringLiteral("editManyTrackers")).isEmpty());
        QCOMPARE(listOf(ids[0]), (QStringList{moved + QStringLiteral("@0"), t2 + QStringLiteral("@0"), fresh + QStringLiteral("@1")}));
        QCOMPARE(listOf(ids[1]), (QStringList{moved + QStringLiteral("@0"), fresh + QStringLiteral("@1")}));
        QCOMPARE(listOf(ids[2]), (QStringList{t4 + QStringLiteral("@0"), fresh + QStringLiteral("@1")}));
        disconnect(c);
        // no torrent selected: the entry is greyed
        l->clearSelection();
        int plainRow = -1;
        for (int i = 0; i < l->visibleRowCount() && plainRow < 0; ++i)
            if (page()->downloadModel()->transferFor(l->mapToSource(l->visibleRow(i))).hashes.btih.isEmpty())
                plainRow = i;
        QMenu *m = rightClick(l, l->visibleRow(plainRow));
        QVERIFY(!m->findChild<QAction *>(QStringLiteral("actEditTrackers"))->isEnabled());
        uib::closeMenus();
    }

    void changeDestinationOnceForAll()
    {
        MxListView *l = list("downloadList");
        l->collapseAll();
        selectAll(l);
        QMenu *m = rightClick(l, l->visibleRow(0));
        QAction *a = nullptr;
        for (QAction *x : m->actions())
            if (plain(x).startsWith(QStringLiteral("Change Destination")))
                a = x;
        QVERIFY(a && a->isEnabled());
        const QSet<QString> t = targetsOf(a);
        QVERIFY(t.size() >= 2);
        m_dirAsked = 0;
        m_messages.clear();
        a->trigger();
        uib::closeMenus();
        QCOMPARE(m_dirAsked, 1);
        QVERIFY2(TransfersPage::s_dirTitle.contains(QString::number(t.size())), qPrintable(TransfersPage::s_dirTitle));
        int moved = 0;
        for (const TransferInfo &x : downloads())
            if (t.contains(x.id) && x.savePath.startsWith(m_dir.path() + QStringLiteral("/elsewhere")))
                ++moved;
        // the ones that cannot move (a running torrent) are named together, once
        QVERIFY(moved >= 1);
        QVERIFY(moved == t.size() || m_messages.size() == 1);
    }

    // Select All with expanded downloads, then Cancel / Clear / Delete File: the downloads go (not only
    // their sources), after one question with the number
    void removeAfterSelectAllExpanded()
    {
        MxListView *l = list("downloadList");
        // Delete File... from the menu
        l->expandAll();
        selectAll(l);
        int files = fileRowsSelected(l);
        QVERIFY(files >= 4);
        m_removeQuestions.clear();
        QMenu *m = rightClick(l, l->visibleRow(1));
        QAction *del = m->findChild<QAction *>(QStringLiteral("actDeleteFile"));
        QVERIFY(del && targetsOf(del).size() == files);
        // keep a few: only the first four are deleted, the rest stay for Clear / Cancel below
        l->clearSelection();
        for (int i = 0, k = 0; i < l->visibleRowCount() && k < 2; ++i)
            if (!l->visibleRow(i).parent().isValid()) {
                l->selectionModel()->select(l->visibleRow(i), QItemSelectionModel::Select | QItemSelectionModel::Rows);
                for (int c = 0; c < l->model()->rowCount(l->visibleRow(i)); ++c)
                    l->selectionModel()->select(l->model()->index(c, 0, l->visibleRow(i)), QItemSelectionModel::Select | QItemSelectionModel::Rows);
                ++k;
            }
        uib::closeMenus();
        int before = int(downloads().size());
        m = rightClick(l, l->visibleRow(0));
        del = m->findChild<QAction *>(QStringLiteral("actDeleteFile"));
        QCOMPARE(targetsOf(del).size(), 2);
        del->trigger();
        uib::closeMenus();
        QCOMPARE(m_removeQuestions.size(), 1);
        QCOMPARE(int(downloads().size()), before - 2);
        // the Delete key (Clear) with Select All and expanded rows
        m_app.core->settings()->setValue(keys::transfers::RemoveAction, QString());
        l->expandAll();
        selectAll(l);
        files = fileRowsSelected(l);
        m_removeQuestions.clear();
        before = int(downloads().size());
        QTest::keyClick(l, Qt::Key_Delete);
        QCOMPARE(m_removeQuestions.size(), 1);
        QVERIFY2(m_removeQuestions.first().contains(QString::number(files)), qPrintable(m_removeQuestions.first()));
        QCOMPARE(int(downloads().size()), before - files);
    }

    void uploadMenu()
    {
        MxListView *l = list("uploadList");
        selectAll(l);
        const int n = l->selectionModel()->selectedRows(0).size();
        QVERIFY(n >= 3);
        QVERIFY(checkMenu(l, 1, QStringLiteral("Clear"), n));
        // a refused priority (a Gnutella upload) stays as it was and is said
        int gnut = -1;
        for (int i = 0; i < l->visibleRowCount(); ++i)
            if (page()->uploadModel()->transferFor(l->mapToSource(l->visibleRow(i))).peer.net == Net::Gnutella)
                gnut = i;
        QVERIFY(gnut >= 0);
        l->clearSelection();
        QMenu *m = rightClick(l, l->visibleRow(gnut));
        find(m, QStringLiteral("x10"))->trigger();
        uib::closeMenus();
        QVERIFY(page()->statusFields().join(QLatin1Char(' ')).contains(QStringLiteral("cannot be changed")));
        m = rightClick(l, l->visibleRow(gnut));
        QVERIFY(find(m, QStringLiteral("Normal"))->isChecked());
        uib::closeMenus();
        // Clear on all
        selectAll(l);
        m = rightClick(l, l->visibleRow(0));
        find(m, QStringLiteral("Clear"))->trigger();
        uib::closeMenus();
        QCOMPARE(int(m_app.core->transfers()->uploads().size()), 0);
    }

    void searchMenu()
    {
        m_app.mw->startSearch(QStringLiteral("linux"));
        MxListView *l = nullptr;
        QTRY_VERIFY((l = list("searchResults")) && l->isVisible() && l->visibleRowCount() > 5);
        l->collapseAll();
        selectAll(l);
        const int n = l->selectionModel()->selectedRows(0).size();
        QVERIFY(checkMenu(l, 2, QStringLiteral("Copy Name"), n));
        find(uib::openMenu(), QStringLiteral("Copy Name"))->trigger();
        uib::closeMenus();
        QCOMPARE(QGuiApplication::clipboard()->text().split(QLatin1Char('\n')).size(), n);
        shiftRange(l, 0, 3);
        QVERIFY(checkMenu(l, 1, QStringLiteral("Download"), 4));
        uib::closeMenus();
    }

    void sharedMenu()
    {
        m_app.mw->showPage(QStringLiteral("shared"));
        MxListView *l = list("sharedList");
        QTRY_VERIFY(l->visibleRowCount() > 2);
        l->expandAll();
        QTRY_VERIFY(l->visibleRowCount() > 6);
        selectAll(l);
        const int n = l->selectionModel()->selectedRows(0).size();
        // a file row and a folder row: every entry for all
        int fileRow = -1, folderRow = -1;
        for (int i = 0; i < l->visibleRowCount(); ++i) {
            int &slot = l->visibleRow(i).parent().isValid() ? fileRow : folderRow;
            if (slot < 0)
                slot = i;
        }
        QVERIFY(fileRow >= 0 && folderRow >= 0);
        QMenu *m = rightClick(l, l->visibleRow(fileRow));
        QAction *del = m->findChild<QAction *>(QStringLiteral("actDeleteFile"));
        QCOMPARE(targetsOf(del).size(), n);
        QVERIFY(checkMenu(l, fileRow, plain(del), n));
        m = rightClick(l, l->visibleRow(folderRow));
        QVERIFY(checkMenu(l, folderRow, plain(m->findChild<QAction *>(QStringLiteral("actDeleteFolder"))), n));
        uib::closeMenus();
        shiftRange(l, 1, 3);
        m = rightClick(l, l->visibleRow(2));
        QVERIFY(checkMenu(l, 2, plain(m->findChild<QAction *>(QStringLiteral("actDeleteFile")) ? m->findChild<QAction *>(QStringLiteral("actDeleteFile"))
                                                                                               : m->findChild<QAction *>(QStringLiteral("actDeleteFolder"))),
                          3));
        uib::closeMenus();
    }

    void hotlistMenu()
    {
        m_app.mw->showPage(QStringLiteral("hotlist"));
        MxListView *l = list("hotlistList");
        QTRY_VERIFY(l && l->isVisible());
        selectAll(l);
        int n = 0, firstUser = -1;
        for (const QModelIndex &i : l->selectionModel()->selectedRows(0))
            if (!i.data().toString().startsWith(QStringLiteral("Online")) && !i.data().toString().startsWith(QStringLiteral("Offline")) &&
                !i.data().toString().startsWith(QStringLiteral("Temporary")))
                ++n;
        for (int i = 0; i < l->visibleRowCount() && firstUser < 0; ++i) {
            const QString t = l->visibleRow(i).data().toString();
            if (!t.startsWith(QStringLiteral("Online")) && !t.startsWith(QStringLiteral("Offline")) && !t.startsWith(QStringLiteral("Temporary")))
                firstUser = i;
        }
        QVERIFY(n >= 2 && firstUser >= 0);
        QVERIFY(checkMenu(l, firstUser, QStringLiteral("Remove"), n));
        const int before = int(m_app.core->users()->hotlist().size());
        find(uib::openMenu(), QStringLiteral("Remove"))->trigger();
        uib::closeMenus();
        QVERIFY(int(m_app.core->users()->hotlist().size()) <= before - 2);
        m_app.mw->showPage(QStringLiteral("hotlist"));
    }

    void chatLists()
    {
        m_app.mw->showPage(QStringLiteral("chat"));
        auto *p = m_app.mw->findChild<ChatPage *>();
        MxListView *ch = list("channelList");
        QTRY_VERIFY(ch && ch->visibleRowCount() > 3);
        QTest::qWait(300);   // the demo room list arrives in parts: select once it is complete
        QTRY_VERIFY(ch->visibleRowCount() > 3);
        shiftRange(ch, 0, 2);
        QCOMPARE(ch->selectionModel()->selectedRows(0).size(), 3);
        QVERIFY(checkMenu(ch, 1, QStringLiteral("Copy Channel Name"), 3));
        find(uib::openMenu(), QStringLiteral("Copy Channel Name"))->trigger();
        uib::closeMenus();
        QCOMPARE(QGuiApplication::clipboard()->text().split(QLatin1Char('\n')).size(), 3);
        p->join(QStringLiteral("Linux Users"));
        MxListView *u = nullptr;
        QTRY_VERIFY((u = list("chatUserList")) && u->isVisible() && u->visibleRowCount() > 3);
        selectAll(u);
        const int n = u->selectionModel()->selectedRows(0).size();
        QVERIFY(checkMenu(u, 2, QStringLiteral("Copy Name"), n));
        uib::closeMenus();
    }

    void networksMenu()
    {
        m_app.mw->showPage(QStringLiteral("networks"));
        // [maps-1] the list of networks, then the list of every network's tab
        Page *page = m_app.mw->page(QStringLiteral("networks"));
        QVERIFY(page->selectSubTab(QStringLiteral("overview")));
        MxListView *l = list("networkList");
        QTRY_VERIFY(l && l->visibleRowCount() > 3);
        selectAll(l);
        QVERIFY(checkMenu(l, 1, QStringLiteral("Connect"), l->selectionModel()->selectedRows(0).size()));
        uib::closeMenus();
        QVERIFY(page->selectSubTab(QStringLiteral("ed2k")));
        l = list("serverList_ed2k");
        QTRY_VERIFY(l && l->visibleRowCount() > 2);
        selectAll(l);
        QVERIFY(checkMenu(l, 1, QStringLiteral("Connect"), l->selectionModel()->selectedRows(0).size()));
        uib::closeMenus();
    }

    void browseAndIgnored()
    {
        m_app.mw->openBrowse(uib::user(QStringLiteral("Pim605_12345")));
        auto *w = m_app.mw->findChild<BrowseWindow *>();
        QVERIFY(w);
        QTRY_VERIFY(!w->isLoading());
        MxListView *l = w->list();
        shiftRange(l, 1, 4);
        QMenu *m = rightClick(l, l->visibleRow(2));
        QVERIFY(m);
        QCOMPARE(l->selectionModel()->selectedRows(0).size(), 4);
        QSet<QString> all = targetsOf(find(m, QStringLiteral("Download")));
        QVERIFY(all.size() >= 3);
        QStringList bad = walk(m, all, 4);
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; "))));
        uib::closeMenus();
        w->close();
        m_app.mw->openIgnored();
        auto *iw = m_app.mw->findChild<IgnoredWindow *>();
        QVERIFY(iw);
        MxListView *il = listIn(iw, "ignoredList");
        QTRY_VERIFY(il->visibleRowCount() >= 2);
        selectAll(il);
        const int n = il->selectionModel()->selectedRows(0).size();
        QVERIFY(checkMenu(il, 1, QStringLiteral("Remove"), n));
        uib::closeMenus();
        iw->close();
    }
};

QTEST_MAIN(TstIss3)
#include "tst_iss3.moc"

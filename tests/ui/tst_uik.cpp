// SPDX-License-Identifier: GPL-3.0-or-later
// [ui-k] Transfers: both lists sort by every column by value, also while they change (selection, open
// downloads, the scroll position and the rows under the mouse stay), and remember the choice;
// "Download complete" is said once per finished download, never again after a restart; a desktop theme
// changes no font of ours, and a larger normal font never cuts captions off.
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QScrollBar>

#include "uib_helpers.h"
#include "mx/settings_keys.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/widgets.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/transfers_page.h"

using namespace mx;
using namespace mx::ui;

namespace {
TransferInfo dl(const QString &id, const QString &name, qint64 size, qint64 done, TransferState st, int rate = 0, int eta = -1)
{
    TransferInfo t;
    t.id = id;
    t.name = name;
    t.size = size;
    t.done = done;
    t.state = st;
    t.rateDownBps = t.rateUpBps = rate;
    t.etaSec = eta;
    return t;
}
TransferSource source(const QString &user)
{
    TransferSource s;
    s.net = Net::Overlay;
    s.id = user;
    s.user = uib::user(user);
    s.statusText = mx::ShownText::untyped(QStringLiteral("Transferring"));
    return s;
}
QString order(const QAbstractItemModel *m)
{
    QStringList out;
    for (int r = 0; r < m->rowCount(); ++r)
        out << m->index(r, 0).data(IdRole).toString();
    return out.join(QLatin1Char(' '));
}
} // namespace

class TstUik : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    uib::App m_app;
    QStringList m_notified;

    TransfersPage *page() const { return qobject_cast<TransfersPage *>(m_app.mw->page(QStringLiteral("transfers"))); }
    TransferService *ts() const { return m_app.core->transfers(); }
    void clickHeader(MxListView *l, int column)
    {
        QHeaderView *h = l->header();
        QTest::mouseClick(h->viewport(), Qt::LeftButton, Qt::NoModifier,
                          QPoint(h->sectionViewportPosition(column) + h->sectionSize(column) / 2, h->height() / 2));
    }
    void mouseAway(MxListView *v)
    {
        QTest::mouseMove(m_app.mw, QPoint(5, 5));
        QCursor::setPos(m_app.mw->mapToGlobal(QPoint(5, 5)));
        QTRY_VERIFY(!v->viewport()->underMouse());
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        MainWindow::s_notifyHook = [this](const QString &n) { m_notified << n; };
        m_app.start(m_dir.filePath(QStringLiteral("p")));
        m_app.mw->showPage(QStringLiteral("transfers"));
    }
    void cleanupTestCase()
    {
        m_app.stop();
        MainWindow::s_notifyHook = nullptr;
    }

    // every column by its value, not by its text; rows with nothing in the column last both ways
    void valuesOfEveryColumn()
    {
        using S = TransferState;
        for (bool uploads : {false, true}) {
            TransferModel m(nullptr, uploads);
            auto add = [&](TransferInfo t, const QString &user, int users) {
                t.isUpload = uploads;
                t.peer = uib::user(user);
                t.sourcesTotal = users;
                t.networks = {users > 5 ? Net::BitTorrent : Net::Overlay};
                t.peer.net = t.networks.first();
                m.addTransfer(t);
            };
            add(dl("a", "ubuntu.iso", 5900000000, 100, S::Transferring, 900, 7200), "carl", 12);
            add(dl("b", "Big Buck Bunny.mkv", 700000000, 350000000, S::Transferring, 80000, 59), "Anna", 3);
            add(dl("c", "debian.iso", 9000, 9000, S::Completed), "bert", 100);
            add(dl("d", "Alpine.iso", 0, 0, S::Paused), "dora", 1);
            QCOMPARE(order(&m), QStringLiteral("a b c d"));
            const struct { int col; const char *asc, *desc; } want[] = {
                {transfers::DFile, "d b c a", "a c b d"},
                {transfers::DUser, uploads ? "b c a d" : "d b a c", uploads ? "d a c b" : "c a b d"},
                {transfers::DBytes, "c b a d", "a b c d"},       // no size known: last
                {transfers::DStatus, "c b a d", "d a b c"},      // complete, running (by progress), paused
                {transfers::DRate, "a b c d", "b a c d"},        // no rate: last
                {transfers::DTimeLeft, "b a c d", "a b c d"},    // 59 s before 2 h; none: last
            };
            for (const auto &w : want) {
                m.sort(w.col, Qt::AscendingOrder);
                QCOMPARE(order(&m), QString::fromLatin1(w.asc));
                m.sort(w.col, Qt::DescendingOrder);
                QCOMPARE(order(&m), QString::fromLatin1(w.desc));
            }
            m.sort(transfers::DSpeed, Qt::AscendingOrder);
            QStringList nets;
            for (int r = 0; r < 4; ++r)
                nets << m.index(r, transfers::DSpeed).data().toString().toLower();
            QVERIFY(std::is_sorted(nets.cbegin(), nets.cend()));
            m.sort(-1);   // nobody sorts: the order they were added in
            QCOMPARE(order(&m), QStringLiteral("a b c d"));
        }
    }

    // a source stays under its download (its index, its parent) when rows move, come and go
    void sourcesStayWithTheirDownload()
    {
        TransferModel m(nullptr, false);
        m.setSortInterval(0);
        for (int i = 0; i < 5; ++i) {
            TransferInfo t = dl(QStringLiteral("t%1").arg(i), QStringLiteral("f%1").arg(i), 100 + i, 0, TransferState::Transferring);
            t.sources = {source(QStringLiteral("u%1-a").arg(i)), source(QStringLiteral("u%1-b").arg(i))};
            m.addTransfer(t);
        }
        const QPersistentModelIndex src = m.index(1, 1, m.index(3, 0));
        const QPersistentModelIndex file = m.index(3, 0);
        auto check = [&] {
            QVERIFY(src.isValid() && file.isValid());
            QCOMPARE(m.sourceFor(src).id, QStringLiteral("u3-b"));
            QCOMPARE(m.transferFor(src).id, QStringLiteral("t3"));
            QCOMPARE(QModelIndex(src.parent()), QModelIndex(file));
            QCOMPARE(m.rowOfId(QStringLiteral("t3")), file.row());
        };
        m.sort(transfers::DBytes, Qt::DescendingOrder);
        QCOMPARE(order(&m), QStringLiteral("t4 t3 t2 t1 t0"));
        check();
        m.removeTransfer(QStringLiteral("t4"));
        check();
        TransferInfo big = dl(QStringLiteral("t9"), QStringLiteral("f9"), 900, 0, TransferState::Queued);
        big.sources = {source(QStringLiteral("u9-a"))};
        m.addTransfer(big);   // at its place at once
        QCOMPARE(order(&m), QStringLiteral("t9 t3 t2 t1 t0"));
        check();
        TransferInfo t = m.transferFor(file);
        t.size = 1;
        m.updateTransfer(t);
        QTRY_COMPARE(order(&m), QStringLiteral("t9 t2 t1 t0 t3"));
        check();
        m.sort(-1);
        QCOMPARE(order(&m), QStringLiteral("t0 t1 t2 t3 t9"));
        check();
    }

    void headerClicksSortBothLists()
    {
        struct L { MxListView *view; TransferModel *model; };
        for (const L &l : {L{page()->downloadList(), page()->downloadModel()}, L{page()->uploadList(), page()->uploadModel()}}) {
            const QString natural = order(l.model);
            QVERIFY(l.model->rowCount() > 3);
            clickHeader(l.view, transfers::DBytes);
            auto sizes = [&] {
                QList<qint64> out;
                for (int r = 0; r < l.model->rowCount(); ++r)
                    if (const qint64 s = l.model->transferAt(r).size; s > 0)
                        out << s;
                return out;
            };
            QList<qint64> s = sizes();
            QVERIFY(std::is_sorted(s.cbegin(), s.cend()));
            QVERIFY(order(l.model) != natural);
            clickHeader(l.view, transfers::DBytes);
            s = sizes();
            QVERIFY(std::is_sorted(s.crbegin(), s.crend()));
            clickHeader(l.view, transfers::DBytes);   // the third click: no arrow, the order of arrival
            QCOMPARE(l.view->header()->sortIndicatorSection(), -1);
            QCOMPARE(order(l.model), natural);
        }
    }

    // live updates: the order follows, the view keeps what the user has
    void liveUpdatesKeepTheView()
    {
        MxListView *v = page()->downloadList();
        TransferModel *m = page()->downloadModel();
        m->setSortInterval(20);
        mouseAway(v);   // a real cursor may stand there (Windows, macOS)
        const QString before = order(m);
        QList<TransferInfo> rows;
        for (int i = 0; i < 60; ++i) {
            rows << dl(QStringLiteral("live%1").arg(i), QStringLiteral("live %1.iso").arg(i), 1000, 10, TransferState::Transferring, 1000 * (i + 1), 60);
            rows.last().sources = {source(QStringLiteral("s%1").arg(i))};
            emit ts()->transferAdded(rows.last());
        }
        v->sortByColumn(transfers::DRate, Qt::DescendingOrder);
        auto idx = [&](int i) { return m->index(m->rowOfId(rows[i].id), 0); };
        v->selectRow(idx(30));
        v->expand(idx(30));
        v->expand(idx(40));
        v->verticalScrollBar()->setValue(7);
        // every rate changes: the list turns round
        for (int i = 0; i < 60; ++i) {
            rows[i].rateDownBps = 1000 * (60 - i);
            emit ts()->transferChanged(rows[i]);
        }
        auto sorted = [&] {
            for (int r = 1; r < m->rowCount(); ++r)
                if (m->transferAt(r).state == TransferState::Transferring && m->transferAt(r).rateDownBps > m->transferAt(r - 1).rateDownBps)
                    return false;
            return true;
        };
        QTRY_VERIFY(sorted());
        QVERIFY(m->rowOfId(rows[0].id) < m->rowOfId(rows[59].id));
        QCOMPARE(v->selectedSourceRows().size(), 1);
        QCOMPARE(m->transferFor(v->selectedSourceRows().first()).id, rows[30].id);
        QCOMPARE(m->transferFor(v->currentSourceIndex()).id, rows[30].id);
        for (int i = 0; i < 60; ++i)
            QCOMPARE(v->isExpanded(idx(i)), i == 30 || i == 40);
        QCOMPARE(v->verticalScrollBar()->value(), 7);
        // the mouse is over the rows: nothing moves below it, new rows come at the end
        QTest::mouseMove(v->viewport(), QPoint(50, 20));
        QCursor::setPos(v->viewport()->mapToGlobal(QPoint(50, 20)));
        QTRY_VERIFY(v->viewport()->underMouse());
        const QString held = order(m);
        rows[0].rateDownBps = 1;
        emit ts()->transferChanged(rows[0]);
        rows << dl(QStringLiteral("liveNew"), QStringLiteral("new.iso"), 1000, 10, TransferState::Transferring, 99999999, 60);
        emit ts()->transferAdded(rows.last());
        QTest::qWait(150);
        QCOMPARE(order(m), held + QStringLiteral(" liveNew"));
        // it leaves: the order is right again
        mouseAway(v);
        QTRY_COMPARE(m->rowOfId(QStringLiteral("liveNew")), 0);
        QVERIFY(sorted());
        for (const TransferInfo &t : std::as_const(rows))
            emit ts()->transferRemoved(t.id, false);
        v->sortByColumn(-1, Qt::AscendingOrder);
        QCOMPARE(order(m), before);
    }

    // a menu or a button acts on the row it was opened for, in a sorted list too
    void actionsHitTheRightRow()
    {
        MxListView *v = page()->downloadList();
        TransferModel *m = page()->downloadModel();
        v->sortByColumn(transfers::DFile, Qt::DescendingOrder);
        for (int r = 0; r < m->rowCount(); ++r) {
            const TransferInfo t = m->transferAt(r);
            if (t.state != TransferState::Transferring)
                continue;
            v->selectRow(m->index(r, 0));
            page()->showDownloadMenu(m->index(r, 0), QPoint(5, 5));
            QTest::qWait(10);
            QAction *a = uib::menuAction(uib::openMenu(), QStringLiteral("Pause"));
            QVERIFY(a);
            a->trigger();
            uib::closeMenus();
            QCOMPARE(ts()->transfer(t.id).state, TransferState::Paused);
            int paused = 0;
            for (const TransferInfo &x : ts()->downloads())
                paused += x.state == TransferState::Paused && x.id != t.id && x.name == t.name;
            QCOMPARE(paused, 0);
            ts()->resume(t.id);
            break;
        }
    }

    void theChoiceSurvivesARestart()
    {
        page()->downloadList()->sortByColumn(transfers::DBytes, Qt::DescendingOrder);
        page()->uploadList()->sortByColumn(transfers::UFile, Qt::AscendingOrder);
        m_app.stop();
        m_app.start(m_dir.filePath(QStringLiteral("p")));
        m_app.mw->showPage(QStringLiteral("transfers"));
        QCOMPARE(page()->downloadList()->header()->sortIndicatorSection(), int(transfers::DBytes));
        TransferModel *m = page()->downloadModel();
        QVERIFY(m->rowCount() > 3);
        for (int r = 1; r < m->rowCount(); ++r)
            QVERIFY(m->transferAt(r).size <= m->transferAt(r - 1).size);
        m = page()->uploadModel();
        for (int r = 1; r < m->rowCount(); ++r)
            QVERIFY(QString::compare(m->transferAt(r).name, m->transferAt(r - 1).name, Qt::CaseInsensitive) >= 0);
    }

    // issue 19: the core restores its downloads after the window exists
    void finishedDownloadsAreAnnouncedOnce()
    {
        m_notified.clear();
        TransferInfo old = dl(QStringLiteral("old"), QStringLiteral("old.iso"), 1000, 1000, TransferState::Completed);
        old.finishedBefore = true;
        emit ts()->transferAdded(old);
        emit ts()->transferChanged(old);
        // a restored torrent that is checked and seeds again
        TransferInfo seed = old;
        seed.id = QStringLiteral("seed");
        seed.state = TransferState::Verifying;
        emit ts()->transferAdded(seed);
        seed.state = TransferState::Seeding;
        emit ts()->transferChanged(seed);
        old.state = TransferState::Verifying;
        emit ts()->transferChanged(old);
        old.state = TransferState::Completed;
        emit ts()->transferChanged(old);
        QCOMPARE(m_notified, QStringList());
        // finished while the core started (the interrupted move): news, once
        TransferInfo now = dl(QStringLiteral("now"), QStringLiteral("now.iso"), 1000, 1000, TransferState::Completed);
        emit ts()->transferAdded(now);
        emit ts()->transferChanged(now);
        QCOMPARE(m_notified, QStringList{QStringLiteral("now.iso")});
        // the check found damage, it was downloaded again: news again
        old.state = TransferState::Transferring;
        old.finishedBefore = false;
        emit ts()->transferChanged(old);
        old.state = TransferState::Completed;
        emit ts()->transferChanged(old);
        QCOMPARE(m_notified, QStringList({QStringLiteral("now.iso"), QStringLiteral("old.iso")}));
        for (const char *id : {"old", "seed", "now"})
            emit ts()->transferRemoved(QString::fromLatin1(id), false);
    }

    // issue 8: fonts a desktop theme gives to widget classes do not reach the window
    void desktopFontsDoNotReachTheWindow()
    {
        for (const char *c : {"QLabel", "QPushButton", "QMenu", "QAbstractItemView", "QHeaderView", "QCheckBox"})
            QApplication::setFont(QFont(QStringLiteral("Sans Serif"), 10), c);
        installClassicLook(qApp);
        for (const char *c : {"QLabel", "QPushButton", "QMenu", "QAbstractItemView", "QHeaderView", "QCheckBox"})
            QCOMPARE(QApplication::font(c), normalFont());
        QLabel fresh(QStringLiteral("text"));
        QCOMPARE(fresh.font().pixelSize(), 11);
        QCOMPARE(fresh.font().family(), normalFont().family());
    }

    // a larger normal font (chosen in Settings): captions shrink to the standard size, never cut
    void largerFontCutsNothing()
    {
        QFont big = normalFont();
        big.setPixelSize(13);
        const QString text = QStringLiteral("Auto Enter Queue - 100");
        const int w = QFontMetrics(big).horizontalAdvance(text);
        QCOMPARE(fitFont(big, text, w), big);
        QCOMPARE(fitFont(big, text, 10).pixelSize(), 11);
        QVERIFY(QFontMetrics(fitFont(big, text, w - 4)).horizontalAdvance(text) <= w - 4);
        QCOMPARE(fitFont(normalFont(), text, 10), normalFont());
    }
};

QTEST_MAIN(TstUik)
#include "tst_uik.moc"

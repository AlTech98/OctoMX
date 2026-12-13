// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-10] On the Transfers page (demo core):
//  - issue #36: Add Torrent... and Add Link... in the row of Clear Complete; they run the actions of the menu entries
//    Open Torrent File... and Paste Link... (one code path), which every menu of the download list has, also the menu
//    of a file row and of a source row. The rows of buttons fit with no text cut at the smallest window the program
//    allows at 100, 125 and 150 %, also with the Hotlist beside the page: they shrink, then take more lines;
//  - issue #41: the Network cell of every kind of row says something true (the engine's part:
//    tests/engine/tst_engine_netcol.cpp): a download with no source yet "None yet", a finished file offered nowhere
//    "Not shared", the networks otherwise; an upload names its network; the placeholders sort after the networks and
//    the text filter finds them.
#include <QtCore/QDir>
#include <QtGui/QContextMenuEvent>
#include <QtTest/QtTest>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMenu>

#include "uib_helpers.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/text_filter.h"
#include "ui/kit/theme.h"
#include "ui/kit/widgets.h"
#include "ui/models/roles.h"
#include "ui/models/search_model.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/transfers_page.h"

using namespace mx;
using namespace mx::ui;

namespace {
QAction *find(QMenu *m, const QString &text)
{
    if (!m)
        return nullptr;
    for (QAction *a : m->actions())
        if (a->text().remove(QLatin1Char('&')) == text)
            return a;
    return nullptr;
}

TransferInfo row(const QString &id, TransferState st, const QList<Net> &nets)
{
    TransferInfo t;
    t.id = id;
    t.name = id + QStringLiteral(".bin");
    t.size = 1000;
    t.done = st == TransferState::Completed || st == TransferState::Seeding ? 1000 : 10;
    t.state = st;
    t.networks = nets;
    return t;
}

// the pictures of the report (MX_ISS10_SHOTS = a folder): every kind of row, with names of free files only
void pictureRows(TransfersPage *page)
{
    auto *down = qobject_cast<TransferModel *>(page->downloadList()->model());
    auto *up = qobject_cast<TransferModel *>(page->uploadList()->model());
    QVERIFY(down && up);
    for (TransferModel *m : {down, up})
        while (m->transferCount() > 0)
            m->removeTransfer(m->transferAt(0).id);
    auto add = [down](const QString &name, TransferState st, const QString &status, const QList<Net> &nets, int i2p = -1, bool now = false) {
        TransferInfo t = row(name, st, nets);
        t.id = name;
        t.name = name;
        t.size = 3654957056;
        t.done = st == TransferState::Completed || st == TransferState::Seeding ? t.size : t.size / 3;
        t.statusText = mx::ShownText::untyped(status);
        t.i2pMode = i2p;
        t.i2pNow = now;
        down->addTransfer(t);
    };
    add(QStringLiteral("ubuntu-24.04-desktop-amd64.iso"), TransferState::FindingSources, QStringLiteral("Finding sources..."), {});
    add(QStringLiteral("debian-13.2.0-amd64-DVD-1.iso"), TransferState::Transferring, QString(), {Net::BitTorrent, Net::ED2K, Net::Http}, 0);
    add(QStringLiteral("big_buck_bunny_1080p.mkv"), TransferState::Completed, QStringLiteral("Complete"),
        {Net::ED2K, Net::Kad, Net::Gnutella, Net::Overlay, Net::Soulseek});
    add(QStringLiteral("big_buck_bunny_720p.mkv"), TransferState::Completed, QStringLiteral("Complete"), {});
    add(QStringLiteral("ubuntu-24.04-live-server-amd64.iso"), TransferState::Seeding, QStringLiteral("Seeding"), {Net::BitTorrent}, 0);
    add(QStringLiteral("debian-13.2.0-amd64-netinst.iso"), TransferState::Seeding, QStringLiteral("Seeding"), {Net::BitTorrent, Net::ED2K, Net::Kad}, 1, true);
    add(QStringLiteral("ubuntu-22.04.5-desktop-amd64.iso"), TransferState::Seeding, QStringLiteral("Seeding"), {Net::BitTorrent}, 2, true);
    TransferInfo u = row(QStringLiteral("big_buck_bunny_480p.mkv"), TransferState::Transferring, {Net::BitTorrent});
    u.isUpload = true;
    u.statusText = mx::ShownText::untyped(QStringLiteral("Uploading"));
    up->addTransfer(u);   // a seed of the library: its network is the upload's own
    TransferInfo u2 = row(QStringLiteral("debian-13.2.0-amd64-netinst.iso "), TransferState::Transferring, {});
    u2.isUpload = true;
    u2.peer.net = Net::Gnutella;
    u2.peer.name = QStringLiteral("198.51.100.4:6346");
    up->addTransfer(u2);
}

void savePicture(QWidget *w, const QString &name)
{
    const QString dir = qEnvironmentVariable("MX_ISS10_SHOTS");
    if (!dir.isEmpty())
        QVERIFY(w->grab().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
}

// every push button of the two halves: inside the page, apart from each other, above its list, its text whole
void checkRows(TransfersPage *page, const QString &what)
{
    for (const char *halfLatin : {"downloadHalf", "uploadHalf"}) {
        const QString halfName = QString::fromLatin1(halfLatin);
        auto *half = page->findChild<QWidget *>(halfName);
        QVERIFY(half);
        QWidget *list = halfName == QLatin1String("downloadHalf") ? static_cast<QWidget *>(page->downloadList())
                                                                  : static_cast<QWidget *>(page->uploadList());
        QList<QPushButton *> btns;
        for (QPushButton *b : half->findChildren<QPushButton *>(QString(), Qt::FindDirectChildrenOnly))
            if (b->isVisible())
                btns << b;
        QVERIFY(btns.size() >= 6);
        for (int i = 0; i < btns.size(); ++i) {
            const QRect r = btns[i]->geometry();
            const QString name = what + QLatin1Char(' ') + btns[i]->objectName();
            QVERIFY2(r.left() >= 0 && r.right() < half->width(), qPrintable(name + QStringLiteral(": outside the page")));
            QVERIFY2(r.bottom() < list->geometry().top(), qPrintable(name + QStringLiteral(": over the list")));
            QString text = btns[i]->text();
            text.remove(QLatin1Char('&'));
            const int need = QFontMetrics(btns[i]->font()).horizontalAdvance(text) + 2 * uiLine();
            QVERIFY2(need <= r.width(), qPrintable(QStringLiteral("%1: '%2' needs %3 px, has %4").arg(name, text).arg(need).arg(r.width())));
            for (int j = i + 1; j < btns.size(); ++j)
                QVERIFY2(!r.intersects(btns[j]->geometry()), qPrintable(name + QStringLiteral(" overlaps ") + btns[j]->objectName()));
        }
    }
}
} // namespace

class TstIss10 : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;

    TransfersPage *page() const { return m_app.mw->findChild<TransfersPage *>(); }
    QMenu *rightClick(MxListView *l, const QModelIndex &v)
    {
        uib::closeMenus();
        QPoint p(20, l->viewport()->height() - 3);   // below the rows: the empty area
        if (v.isValid()) {
            l->scrollTo(v);
            p = l->visualRect(v.sibling(v.row(), 0)).center() + QPoint(20, 0);
            QTest::mouseClick(l->viewport(), Qt::LeftButton, Qt::NoModifier, p);
        } else {
            l->clearSelection();
            if (l->indexAt(p).isValid())
                return nullptr;
        }
        QContextMenuEvent ce(QContextMenuEvent::Mouse, p, l->viewport()->mapToGlobal(p));
        QApplication::sendEvent(l->viewport(), &ce);
        return uib::openMenu();
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_app.start(m_dir.path() + QStringLiteral("/p"));
        m_app.mw->showPage(QStringLiteral("transfers"));
        QTest::qWait(50);
    }
    void cleanupTestCase()
    {
        TransfersPage::s_addLinkHook = nullptr;
        TransfersPage::s_torrentFilesHook = nullptr;
        m_app.stop();
    }

    // #36: the two buttons, first in the row of Clear Complete, with a tip; each runs its menu entry's action
    void buttons()
    {
        auto *add = page()->findChild<PushButton *>(QStringLiteral("dlAddTorrent"));
        auto *link = page()->findChild<PushButton *>(QStringLiteral("dlAddLink"));
        auto *clear = page()->findChild<PushButton *>(QStringLiteral("dlClearComplete"));
        QVERIFY(add && link && clear);
        QCOMPARE(add->text(), QStringLiteral("Add Torrent..."));
        QCOMPARE(link->text(), QStringLiteral("Add Link..."));
        QVERIFY(!add->toolTip().isEmpty() && !link->toolTip().isEmpty());
        QVERIFY(add->isVisible() && link->isVisible());
        QCOMPARE(add->geometry().top(), clear->geometry().top());   // the same row at this width
        QVERIFY(add->geometry().right() < link->geometry().left() && link->geometry().right() < clear->geometry().left());
        QCOMPARE(add->height(), clear->height());   // the same kind of button

        int chooser = 0, dialogs = 0;
        TransfersPage::s_torrentFilesHook = [&chooser] { ++chooser; return QStringList(); };   // cancelled
        TransfersPage::s_addLinkHook = [&dialogs](AddLinkDialog *) { ++dialogs; return false; };
        add->click();
        QCOMPARE(chooser, 1);
        link->click();
        QCOMPARE(dialogs, 1);
        // the same from the menus: the empty area, a file row
        MxListView *l = page()->downloadList();
        int expectChooser = 1, expectDialogs = 1;
        for (const QModelIndex &at : {QModelIndex(), l->model()->index(0, 0)}) {
            QMenu *m = rightClick(l, at);
            QVERIFY2(m, at.isValid() ? "file row" : "empty area");
            QAction *paste = find(m, QStringLiteral("Paste Link..."));
            QAction *open = find(m, QStringLiteral("Open Torrent File..."));
            QVERIFY(paste && open && paste->isEnabled() && open->isEnabled());
            QVERIFY(find(m, QStringLiteral("Open Torrent File To")));
            open->trigger();
            QCOMPARE(chooser, ++expectChooser);
            uib::closeMenus();
            m = rightClick(l, at);
            QVERIFY(m);
            find(m, QStringLiteral("Paste Link..."))->trigger();
            QCOMPARE(dialogs, ++expectDialogs);
            uib::closeMenus();
        }
        // a source row (an expanded download that has sources)
        QModelIndex parentRow;
        for (int i = 0; i < l->model()->rowCount() && !parentRow.isValid(); ++i)
            if (l->model()->rowCount(l->model()->index(i, 0)) > 0)
                parentRow = l->model()->index(i, 0);
        QVERIFY(parentRow.isValid());
        l->expand(parentRow);
        QTest::qWait(20);
        QMenu *m = rightClick(l, l->model()->index(0, 0, parentRow));
        QVERIFY(m);
        QVERIFY(find(m, QStringLiteral("Paste Link...")) && find(m, QStringLiteral("Open Torrent File...")));
        find(m, QStringLiteral("Open Torrent File..."))->trigger();
        QCOMPARE(chooser, ++expectChooser);
        uib::closeMenus();
        l->collapse(parentRow);
    }

    // #36: the rows at the smallest window the program allows, at 100, 125 and 150 %, without and with the Hotlist
    void rowsFitAtTheSmallestWindow()
    {
        for (double scale : {1.0, 1.25, 1.5}) {
            setUiScale(scale);
            installClassicLook(qApp);
            {
                MainWindow mw(m_app.core);
                mw.show();
                QVERIFY(QTest::qWaitForWindowExposed(&mw));
                mw.showPage(QStringLiteral("transfers"));
                mw.resize(mw.minimumSize().width(), qMax(mw.minimumSize().height(), S(560)));
                QTest::qWait(30);
                auto *p = mw.findChild<TransfersPage *>();
                const QString at = QStringLiteral("%1 % at %2 px").arg(int(scale * 100)).arg(mw.width());
                checkRows(p, at);
                pictureRows(p);
                QTest::qWait(30);
                savePicture(&mw, QStringLiteral("rows-%1").arg(int(scale * 100)));
                auto *add = p->findChild<PushButton *>(QStringLiteral("dlAddTorrent"));
                auto *folder = p->findChild<PushButton *>(QStringLiteral("dlOpenIncoming"));
                if (scale == 1.0)   // 400 px: the row of Clear Complete takes two lines, the list starts below them
                    QVERIFY(folder->geometry().top() > add->geometry().bottom());
                mw.setHotlistVisible(true);
                QTest::qWait(30);
                checkRows(p, at + QStringLiteral(" with the Hotlist"));
                savePicture(&mw, QStringLiteral("rows-hotlist-%1").arg(int(scale * 100)));
                mw.setHotlistVisible(false);
                mw.resize(S(1000), S(600));   // room: the classic row, on one line
                QTest::qWait(30);
                checkRows(p, at);
                savePicture(&mw, QStringLiteral("wide-%1").arg(int(scale * 100)));
                QCOMPARE(folder->geometry().top(), add->geometry().top());
                QCOMPARE(add->width(), S(81));
            }
        }
        setUiScale(1.0);
        installClassicLook(qApp);
    }

    // #41: what the Network cell says for each kind of row, how it sorts
    void networkCell()
    {
        TransferModel m(nullptr, false);
        m.addTransfer(row(QStringLiteral("a-fresh"), TransferState::FindingSources, {}));
        m.addTransfer(row(QStringLiteral("b-sources"), TransferState::Transferring, {Net::BitTorrent, Net::ED2K}));
        m.addTransfer(row(QStringLiteral("c-offered"), TransferState::Completed, {Net::Gnutella, Net::Soulseek}));
        m.addTransfer(row(QStringLiteral("d-nowhere"), TransferState::Completed, {}));
        m.addTransfer(row(QStringLiteral("e-seeding"), TransferState::Seeding, {Net::BitTorrent}));
        auto cell = [&m](int r) { return m.index(r, transfers::DSpeed).data().toString(); };
        QStringList cells;
        for (int r = 0; r < m.rowCount(); ++r) {
            QVERIFY2(!cell(r).isEmpty(), qPrintable(m.transferAt(r).id));
            cells << m.transferAt(r).id + QLatin1Char('=') + cell(r);
        }
        QCOMPARE(cells, (QStringList{QStringLiteral("a-fresh=None yet"), QStringLiteral("b-sources=BT+eD2k"), QStringLiteral("c-offered=Gnutella+Soulseek"),
                                     QStringLiteral("d-nowhere=Not shared"), QStringLiteral("e-seeding=BT")}));
        // sorted by the column: the networks in order, the two placeholders last, both ways
        for (Qt::SortOrder o : {Qt::AscendingOrder, Qt::DescendingOrder}) {
            m.sort(transfers::DSpeed, o);
            QStringList ids;
            for (int r = 0; r < m.rowCount(); ++r)
                ids << m.transferAt(r).id;
            QVERIFY2(ids.mid(3).contains(QStringLiteral("a-fresh")) && ids.mid(3).contains(QStringLiteral("d-nowhere")), qPrintable(ids.join(u' ')));
            QCOMPARE(ids.indexOf(QStringLiteral("b-sources")) < ids.indexOf(QStringLiteral("c-offered")), o == Qt::AscendingOrder);
        }
        // the tool tip spells the networks out
        m.sort(-1);
        QCOMPARE(m.index(2, transfers::DSpeed).data(Qt::ToolTipRole).toString(), QStringLiteral("Offered now on: Gnutella, Soulseek"));
        QVERIFY(m.index(3, transfers::DSpeed).data(Qt::ToolTipRole).toString().startsWith(QLatin1String("Not shared")));
        QCOMPARE(m.index(0, transfers::DSpeed).data(Qt::ToolTipRole).toString(), QStringLiteral("No source found yet"));
        // torrents over I2P name it: also over I2P (while I2P is there), only over I2P
        TransferModel t(nullptr, false);
        TransferInfo also = row(QStringLiteral("f-also"), TransferState::Seeding, {Net::BitTorrent, Net::ED2K});
        also.i2pMode = 1;
        also.i2pNow = true;
        t.addTransfer(also);
        TransferInfo alsoDown = also;
        alsoDown.id = QStringLiteral("g-also-no-i2p");
        alsoDown.i2pNow = false;   // I2P is not ready: on the open network only
        t.addTransfer(alsoDown);
        TransferInfo only = row(QStringLiteral("h-only"), TransferState::Seeding, {Net::BitTorrent});
        only.i2pMode = 2;
        only.i2pNow = true;
        t.addTransfer(only);
        QCOMPARE(t.index(0, transfers::DSpeed).data().toString(), QStringLiteral("BT+I2P+eD2k"));
        QCOMPARE(t.index(1, transfers::DSpeed).data().toString(), QStringLiteral("BT+eD2k"));
        QCOMPARE(t.index(2, transfers::DSpeed).data().toString(), QStringLiteral("I2P"));
        QCOMPARE(t.index(2, transfers::DSpeed).data(Qt::ToolTipRole).toString(), QStringLiteral("Offered now on: BitTorrent over I2P"));
        // uploads: the peer's network, else the upload's own (a seed of the library), never an empty cell
        TransferModel u(nullptr, true);
        TransferInfo up = row(QStringLiteral("up-lib"), TransferState::Transferring, {Net::BitTorrent});
        up.isUpload = true;
        u.addTransfer(up);
        TransferInfo up2 = row(QStringLiteral("up-peer"), TransferState::Transferring, {});
        up2.isUpload = true;
        up2.peer.net = Net::Gnutella;
        u.addTransfer(up2);
        QCOMPARE(u.index(0, transfers::USpeed).data().toString(), QStringLiteral("BT"));
        QCOMPARE(u.index(1, transfers::USpeed).data().toString(), QStringLiteral("Gnutella"));
    }

    // #41 [iss-10] round 2: the Network cell ends in "..." when it is too narrow (the Speed column of exact sizes
    // still clips as the original WinMX did); its default width shows any three networks at 100 %; a saved layout keeps its width
    void networkColumnWidth()
    {
        TransferModel m(nullptr, false);
        m.addTransfer(row(QStringLiteral("all"), TransferState::Transferring, {Net::ED2K, Net::Kad, Net::Gnutella, Net::Http, Net::Overlay}));
        QCOMPARE(m.index(0, transfers::DSpeed).data(ClipRole).toBool(), false);
        QCOMPARE(m.index(0, transfers::DStatus).data(ClipRole).toBool(), false);
        QStringList labels;
        for (Net n : {Net::BitTorrent, Net::ED2K, Net::Kad, Net::Gnutella, Net::Http, Net::Overlay, Net::Web, Net::Rats, Net::Soulseek})
            labels << search::netLabel(n);
        labels << QStringLiteral("I2P");
        setUiScale(1.0);
        installClassicLook(qApp);
        MainWindow mw(m_app.core);
        mw.show();
        QVERIFY(QTest::qWaitForWindowExposed(&mw));
        mw.showPage(QStringLiteral("transfers"));
        mw.resize(S(1000), S(600));
        QTest::qWait(30);
        MxListView *l = mw.findChild<TransfersPage *>()->downloadList();
        const QFontMetrics fm(l->font());
        std::sort(labels.begin(), labels.end(), [&fm](const QString &a, const QString &b) { return fm.horizontalAdvance(a) > fm.horizontalAdvance(b); });
        const QString widest = labels.mid(0, 3).join(QLatin1Char('+'));
        const int need = fm.horizontalAdvance(widest) + S(2) + S(4);   // the text starts 2 px in, a gap before the next column
        qInfo("widest three: %s, %d px; the column: %d px", qPrintable(widest), need, l->header()->sectionSize(transfers::DSpeed));
        QVERIFY2(l->header()->sectionSize(transfers::DSpeed) >= need, qPrintable(widest));
        // a layout the user made (as one of an older version, with the narrow column) keeps its width
        Settings *st = m_app.core->settings();
        const QString key = keys::ui::columnsKey(l->stateKey());
        const QVariant before = st->value(key);
        l->header()->resizeSection(transfers::DSpeed, S(70));
        QTest::qWait(30);
        const int kept = l->header()->sectionSize(transfers::DSpeed);
        l->saveState();
        QVERIFY(st->value(key).toMap().contains(QStringLiteral("widths")));
        {
            MainWindow again(m_app.core);
            again.show();
            QVERIFY(QTest::qWaitForWindowExposed(&again));
            again.showPage(QStringLiteral("transfers"));
            again.resize(S(1000), S(600));
            QTest::qWait(30);
            const int w = again.findChild<TransfersPage *>()->downloadList()->header()->sectionSize(transfers::DSpeed);
            QVERIFY2(qAbs(w - kept) <= S(2), qPrintable(QStringLiteral("%1 / %2").arg(w).arg(kept)));
        }
        st->setValue(key, before);
    }

    // #41: the filter of the page finds a row by what its Network cell says
    void filterFindsTheCell()
    {
        MxListView *l = page()->downloadList();
        auto *model = qobject_cast<TransferModel *>(l->model());
        QVERIFY(model);
        const TransferInfo t = row(QStringLiteral("zz-quorbel"), TransferState::Completed, {});
        model->addTransfer(t);
        page()->filterRow()->edit()->setText(QStringLiteral("\"not shared\""));
        QTRY_VERIFY(!l->filterPending());
        QStringList shown;
        for (int i = 0; i < l->model()->rowCount(); ++i)
            if (!l->isRowHidden(i, QModelIndex()))
                shown << l->model()->index(i, 0).data().toString();
        QVERIFY2(shown.contains(QStringLiteral("zz-quorbel.bin")), qPrintable(shown.join(u',')));
        page()->filterRow()->edit()->clear();
        QTRY_VERIFY(!l->filterPending());
        model->removeTransfer(t.id);
    }
};

QTEST_MAIN(TstIss10)
#include "tst_iss10.moc"

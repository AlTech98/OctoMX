// SPDX-License-Identifier: GPL-3.0-or-later
// [bundle-1] a file that is part of a torrent of several files: "Other Files Of This Torrent..." in Search and
// Transfers (only on such a file; Select Files opens with that file ticked; OK asks for the ticked files and the
// download of the torrent widens), the torrent's name in the tool tips, the mark "BT (in torrent)" of the
// collapsed Search row. The demo core (it widens as the engine does; tests/engine/tst_engine_widen.cpp proves the
// engine). MX_BUNDLE1_SHOTS=<folder> keeps pictures at 100 and 150 %, Classic and Modern Dark.
#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QToolTip>
#include <QtWidgets/QTreeWidget>

#include "uib_helpers.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/kit/format.h"
#include "ui/kit/list_view.h"
#include "ui/kit/scale.h"
#include "ui/kit/theme_manager.h"
#include "ui/models/search_model.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/search_page.h"
#include "ui/pages/transfers_page.h"

using namespace mx;
using namespace mx::ui;

namespace {
const QString kTorrent = QStringLiteral("Sample Show Season 1");
const QByteArray kBtih = QByteArray::fromHex("8b91b9b79006d8df9cf5a7b396cbffc96f41c13e");
const QStringList kNames{QStringLiteral("Sample Show 1x01 Pilot.bin"), QStringLiteral("Sample Show 1x02 Second.bin"),
                         QStringLiteral("Sample Show 1x03 Third.bin")};
const QList<qint64> kSizes{3000007, 2000003, 1500001};
qint64 total() { return kSizes[0] + kSizes[1] + kSizes[2]; }

QList<BundleFile> files()
{
    QList<BundleFile> out;
    for (int i = 0; i < 3; ++i) {
        BundleFile f;
        f.path = kTorrent + QLatin1Char('/') + kNames[i];
        f.size = kSizes[i];
        f.index = i;
        out << f;
    }
    return out;
}

SearchHit bundleHit()
{
    SearchHit b;
    b.key = QStringLiteral("btih:") + QString::fromLatin1(kBtih.toHex());
    b.fileName = kTorrent;
    b.size = total();
    b.isBundle = true;
    b.hashes.btih = kBtih;
    b.files = files();
    b.networks = {Net::BitTorrent};
    SearchSource s;
    s.net = Net::BitTorrent;
    s.connection = QStringLiteral("DHT");
    b.sources << s;
    return b;
}

// file idx as an eD2k row whose torrent is a source of it (as SearchMerger::relinkAll makes it)
SearchHit insideHit(int idx)
{
    SearchHit h;
    h.key = QStringLiteral("ed2k:bundle1-%1").arg(idx);
    h.fileName = kNames[idx];
    h.size = kSizes[idx];
    h.hashes.ed2k = QByteArray(16, char(0x40 + idx));
    h.networks = {Net::ED2K, Net::BitTorrent};
    SearchSource e;
    e.net = Net::ED2K;
    e.user = uib::user(QStringLiteral("eMuleVisitor"), Net::ED2K);
    h.sources << e;
    SearchSource b;
    b.net = Net::BitTorrent;
    b.connection = QStringLiteral("DHT");
    b.extra.insert(QStringLiteral("candidate"), true);
    b.extra.insert(QStringLiteral("innerOf"), bundleHit().key);
    b.extra.insert(QStringLiteral("insideBundle"), kTorrent);
    b.extra.insert(QStringLiteral("bundlePath"), kTorrent + QLatin1Char('/') + kNames[idx]);
    b.extra.insert(QStringLiteral("btFileIndex"), idx);
    b.extra.insert(QStringLiteral("bundleFiles"), 3);
    b.extra.insert(QStringLiteral("bundleSize"), total());
    h.sources << b;
    return h;
}

SearchHit plainHit()
{
    SearchHit h;
    h.key = QStringLiteral("ed2k:bundle1-plain");
    h.fileName = QStringLiteral("Sample Show Extras.bin");
    h.size = 777777;
    h.hashes.ed2k = QByteArray(16, char(0x51));
    h.networks = {Net::ED2K};
    SearchSource e;
    e.net = Net::ED2K;
    e.user = uib::user(QStringLiteral("eMuleVisitor"), Net::ED2K);
    h.sources << e;
    return h;
}

// a finished download of file `idx` only (it came through the torrent)
TransferInfo insideTransfer(const QString &id, int idx)
{
    TransferInfo t;
    t.id = id;
    t.name = kNames[idx];
    t.size = kSizes[idx];
    t.done = kSizes[idx];
    t.state = TransferState::Completed;
    t.hashes.btih = kBtih;
    t.hashes.btFileIndex = idx;
    t.networks = {Net::BitTorrent};
    t.torrentName = kTorrent;
    t.torrentFiles = files();
    for (BundleFile &f : t.torrentFiles) {
        f.wanted = f.index == idx;
        f.done = f.wanted ? f.size : 0;
    }
    return t;
}

QList<int> ticked(BundleFilesDialog *d)
{
    auto *tree = d->findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
    QList<int> out;
    for (int i = 0; tree && i < tree->topLevelItemCount(); ++i)
        if (tree->topLevelItem(i)->checkState(0) == Qt::Checked)
            out << tree->topLevelItem(i)->data(0, Qt::UserRole).toInt();
    return out;
}

void tick(BundleFilesDialog *d, int index)
{
    auto *tree = d->findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
    for (int i = 0; tree && i < tree->topLevelItemCount(); ++i)
        if (tree->topLevelItem(i)->data(0, Qt::UserRole).toInt() == index)
            tree->topLevelItem(i)->setCheckState(0, Qt::Checked);
}

QAction *otherFiles(QMenu *m)
{
    return m ? m->findChild<QAction *>(QStringLiteral("actOtherFiles")) : nullptr;
}

QString partOf()
{
    return QStringLiteral("Part of the torrent: %1, 3 files, %2").arg(kTorrent, fmt::size(total()));
}
} // namespace

class TstBundle1 : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    uib::App m_app;

    SearchTab *searchTab(const QList<SearchHit> &hits)
    {
        m_app.mw->showPage(QStringLiteral("search"));
        auto *sp = qobject_cast<SearchPage *>(m_app.mw->page(QStringLiteral("search")));
        SearchTab *tab = sp ? sp->newTab(true) : nullptr;
        if (tab) {
            tab->model()->applyHits(hits);
            QTest::qWait(30);
        }
        return tab;
    }
    QModelIndex rowOf(SearchTab *tab, const QString &key)
    {
        MxListView *list = tab->list();
        for (int r = 0; r < list->model()->rowCount(); ++r) {
            const QModelIndex vi = list->model()->index(r, 0);
            if (tab->model()->hitFor(list->mapToSource(vi)).key == key)
                return vi;
        }
        return {};
    }
    QMenu *menuOn(SearchTab *tab, const QModelIndex &vi)
    {
        uib::closeMenus();
        MxListView *list = tab->list();
        list->setCurrentIndex(vi);
        list->selectionModel()->select(vi, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        tab->showContextMenu(vi, list->viewport()->mapToGlobal(list->visualRect(vi).center()));
        return uib::openMenu();
    }
    QModelIndex transferRow(TransfersPage *tp, const QString &id)
    {
        auto *down = qobject_cast<TransferModel *>(tp->downloadList()->model());
        for (int r = 0; down && r < down->rowCount(); ++r)
            if (down->transferAt(r).id == id)
                return down->index(r, 0);
        return {};
    }
    QMenu *menuOnTransfer(TransfersPage *tp, const QString &id)
    {
        uib::closeMenus();
        MxListView *l = tp->downloadList();
        const QModelIndex v = l->mapFromSource(transferRow(tp, id));
        if (!v.isValid())
            return nullptr;
        l->scrollTo(v);
        const QPoint p = l->visualRect(v).center() + QPoint(20, 0);
        QTest::mouseClick(l->viewport(), Qt::LeftButton, Qt::NoModifier, p);
        QContextMenuEvent ce(QContextMenuEvent::Mouse, p, l->viewport()->mapToGlobal(p));
        QApplication::sendEvent(l->viewport(), &ce);
        return uib::openMenu();
    }
    TransferInfo transferNow(const QString &id)
    {
        for (const TransferInfo &t : m_app.core->transfers()->downloads())
            if (t.id == id)
                return t;
        return {};
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_app.start(m_dir.path() + QStringLiteral("/p"));
    }
    void cleanupTestCase() { m_app.stop(); }
    void cleanup()
    {
        uib::closeMenus();
        SearchTab::s_otherFilesHook = nullptr;
        TransfersPage::s_otherFilesHook = nullptr;
    }

    // Search: the entry is on a file of the torrent (its row and its source rows), not on the torrent, not on another file
    void searchEntryOnlyOnAFileInside()
    {
        SearchTab *tab = searchTab({bundleHit(), insideHit(0), plainHit()});
        QVERIFY(tab);
        QMenu *m = menuOn(tab, rowOf(tab, insideHit(0).key));
        QVERIFY(m);
        QAction *a = otherFiles(m);
        QVERIFY2(a, "no Other Files Of This Torrent... on a file inside a torrent");
        QCOMPARE(a->text(), QStringLiteral("Other Files Of This Torrent..."));
        QVERIFY(a->isEnabled());
        QVERIFY(!a->statusTip().isEmpty());   // its tip (tips.cpp)
        // the source rows of that file have it too
        const QModelIndex row = rowOf(tab, insideHit(0).key);
        tab->list()->expand(row);
        QTest::qWait(20);
        QCOMPARE(tab->list()->model()->rowCount(row), 2);
        for (int c = 0; c < 2; ++c)
            QVERIFY2(otherFiles(menuOn(tab, tab->list()->model()->index(c, 0, row))), qPrintable(QString::number(c)));
        QVERIFY2(!otherFiles(menuOn(tab, rowOf(tab, bundleHit().key))), "the torrent's own row");
        QVERIFY2(!otherFiles(menuOn(tab, rowOf(tab, plainHit().key))), "a file of no torrent");
    }

    // Search: the tool tip names the torrent, the collapsed row carries the mark in its Network column
    void searchToolTipAndMark()
    {
        SearchTab *tab = searchTab({bundleHit(), insideHit(1), plainHit()});
        QVERIFY(tab);
        auto *model = tab->model();
        const int r = model->rowOfKey(insideHit(1).key);
        QVERIFY(r >= 0);
        for (int col : {int(search::File), int(search::Network)}) {
            const QString tip = model->data(model->index(r, col), Qt::ToolTipRole).toString();
            QVERIFY2(tip.split(QLatin1Char('\n')).contains(partOf()), qPrintable(tip));
        }
        QCOMPARE(model->data(model->index(r, search::Network), Qt::DisplayRole).toString(), QStringLiteral("BT (in torrent)+eD2k"));
        const int p = model->rowOfKey(plainHit().key);
        QVERIFY(!model->data(model->index(p, search::File), Qt::ToolTipRole).toString().contains(QStringLiteral("Part of the torrent")));
        QCOMPARE(model->data(model->index(p, search::Network), Qt::DisplayRole).toString(), QStringLiteral("eD2k"));
        const int b = model->rowOfKey(bundleHit().key);
        QCOMPARE(model->data(model->index(b, search::Network), Qt::DisplayRole).toString(), QStringLiteral("BT"));
        // a torrent that is a source of its own (the file's own torrent) is plain BT
        SearchHit own = insideHit(2);
        own.key = QStringLiteral("ed2k:bundle1-own");
        SearchSource s;
        s.net = Net::BitTorrent;
        s.connection = QStringLiteral("tracker");
        own.sources << s;
        model->applyHits({own});
        QTest::qWait(20);
        QCOMPARE(model->data(model->index(model->rowOfKey(own.key), search::Network), Qt::DisplayRole).toString(),
                 QStringLiteral("BT+eD2k"));
    }

    // Search: the window opens for the torrent with the file ticked; OK asks for the ticked files, and the download of
    // that torrent which holds file 0 widens (one row, the torrent's name, files 0 and 1 wanted, downloads again)
    void searchConfirmWidens()
    {
        mockInsertDownload(m_app.core, insideTransfer(QStringLiteral("bundle1-search"), 0));
        const int before = int(m_app.core->transfers()->downloads().size());
        SearchTab *tab = searchTab({bundleHit(), insideHit(1)});
        QVERIFY(tab);
        QList<int> shown;
        QString title;
        SearchTab::s_otherFilesHook = [&](BundleFilesDialog *d) {
            shown = ticked(d);
            title = d->windowTitle();
            tick(d, 0);   // what it has stays ticked
            return true;
        };
        QAction *a = otherFiles(menuOn(tab, rowOf(tab, insideHit(1).key)));
        QVERIFY(a);
        a->trigger();
        QTRY_COMPARE(shown, QList<int>({1}));
        QCOMPARE(title, QStringLiteral("Select Files To Download"));
        QCOMPARE(int(m_app.core->transfers()->downloads().size()), before);   // no new row
        const TransferInfo t = transferNow(QStringLiteral("bundle1-search"));
        QVERIFY(t.isBundle);
        QCOMPARE(t.name, kTorrent);
        QCOMPARE(t.size, kSizes[0] + kSizes[1]);
        QList<int> wanted;
        for (const BundleFile &f : t.files)
            if (f.wanted) wanted << f.index;
        QCOMPARE(wanted, QList<int>({0, 1}));
        QVERIFY(t.state != TransferState::Completed);
        // Cancel asks for nothing
        SearchTab::s_otherFilesHook = [&](BundleFilesDialog *) { return false; };
        const int n = int(m_app.core->transfers()->downloads().size());
        QAction *b = otherFiles(menuOn(tab, rowOf(tab, insideHit(1).key)));
        QVERIFY(b);
        b->trigger();
        QTest::qWait(20);
        QCOMPARE(int(m_app.core->transfers()->downloads().size()), n);
    }

    // Search: a torrent whose file list the search does not know yet: the status bar says it is fetched, the window
    // opens with the file ticked when the list arrives
    void searchListFetchedFirst()
    {
        SearchTab *tab = searchTab({});
        QVERIFY(tab);
        tab->setTexts(QStringLiteral("sample show"), QString());
        tab->startSearch();
        QTRY_VERIFY(tab->searchId() != 0);
        const quint32 id = tab->searchId();
        SearchHit bare = bundleHit();
        bare.files.clear();
        emit m_app.core->search()->hitsChanged(id, {bare, insideHit(2)});
        tab->flushPending();
        QTest::qWait(20);
        int opened = 0;
        QList<int> shown;
        SearchTab::s_otherFilesHook = [&](BundleFilesDialog *d) {
            ++opened;
            shown = ticked(d);
            return false;
        };
        QAction *a = otherFiles(menuOn(tab, rowOf(tab, insideHit(2).key)));
        QVERIFY(a);
        a->trigger();
        QTest::qWait(50);
        QCOMPARE(opened, 0);
        QCOMPARE(m_app.mw->notice(), QStringLiteral("Fetching the file list of \"%1\"...").arg(kTorrent));
        emit m_app.core->search()->hitsChanged(id, {bundleHit()});   // the list arrives
        QTRY_COMPARE(opened, 1);
        QCOMPARE(shown, QList<int>({2}));
        // no answer: the status bar says why, nothing opens
        emit m_app.core->search()->hitsChanged(id, {bare});
        tab->flushPending();
        QAction *b = otherFiles(menuOn(tab, rowOf(tab, insideHit(2).key)));
        QVERIFY(b);
        b->trigger();
        emit m_app.core->search()->bundleFilesUnavailable(id, bare.key, QStringLiteral("no answer"));
        QTest::qWait(50);
        QCOMPARE(opened, 1);
        QVERIFY2(m_app.mw->notice().startsWith(QStringLiteral("The file list of \"%1\" could not be fetched: ").arg(kTorrent)),
                 qPrintable(m_app.mw->notice()));
        tab->stopSearch();
    }

    // Transfers: the entry only on a download of one file of a torrent of several; its tool tips name the torrent;
    // the window has the file ticked; OK widens the row
    void transfersEntryToolTipAndWiden()
    {
        m_app.mw->showPage(QStringLiteral("transfers"));
        auto *tp = m_app.mw->findChild<TransfersPage *>();
        QVERIFY(tp);
        mockInsertDownload(m_app.core, insideTransfer(QStringLiteral("bundle1-t"), 2));
        TransferInfo plain;
        plain.id = QStringLiteral("bundle1-plain");
        plain.name = QStringLiteral("Sample Show Extras.bin");
        plain.size = 777777;
        plain.done = 777777;
        plain.state = TransferState::Completed;
        mockInsertDownload(m_app.core, plain);
        QTRY_VERIFY(transferRow(tp, QStringLiteral("bundle1-t")).isValid());
        QTRY_VERIFY(transferRow(tp, plain.id).isValid());
        auto *down = qobject_cast<TransferModel *>(tp->downloadList()->model());
        const QModelIndex r = transferRow(tp, QStringLiteral("bundle1-t"));
        for (int col : {int(transfers::DFile), int(transfers::DStatus)}) {
            const QString tip = down->data(r.sibling(r.row(), col), Qt::ToolTipRole).toString();
            QVERIFY2(tip.split(QLatin1Char('\n')).contains(partOf()), qPrintable(tip));
        }
        QVERIFY(!down->data(transferRow(tp, plain.id), Qt::ToolTipRole).toString().contains(QStringLiteral("Part of the torrent")));
        QVERIFY2(!otherFiles(menuOnTransfer(tp, plain.id)), "a download of no torrent");
        QList<int> shown;
        TransfersPage::s_otherFilesHook = [&](BundleFilesDialog *d) {
            shown = ticked(d);
            tick(d, 0);
            return true;
        };
        QAction *a = otherFiles(menuOnTransfer(tp, QStringLiteral("bundle1-t")));
        QVERIFY2(a, "no Other Files Of This Torrent... on a download of one file of a torrent");
        QVERIFY(a->isEnabled());
        a->trigger();
        QTRY_COMPARE(shown, QList<int>({2}));
        TransferInfo t;
        QTRY_VERIFY((t = transferNow(QStringLiteral("bundle1-t"))).isBundle);
        QCOMPARE(t.name, kTorrent);
        QList<int> wanted;
        for (const BundleFile &f : t.files)
            if (f.wanted) wanted << f.index;
        QCOMPARE(wanted, QList<int>({0, 2}));
        QCOMPARE(t.size, kSizes[0] + kSizes[2]);
        QVERIFY(t.state != TransferState::Completed);
        // now the torrent's row: Select Files, no Other Files
        QTRY_VERIFY(down->transferAt(transferRow(tp, QStringLiteral("bundle1-t")).row()).isBundle);
        QMenu *m = menuOnTransfer(tp, QStringLiteral("bundle1-t"));
        QVERIFY(m);
        QVERIFY(!otherFiles(m));
        QVERIFY(uib::menuAction(m, QStringLiteral("Select Files...")));
    }

    // Select Files with no file ticked: an empty list means every file to the core (TransferService::setWantedFiles), so
    // the window cannot give one for "nothing": OK is disabled while nothing is ticked, and every file ticked gives the
    // empty list ("all")
    void selectFilesNothingTicked()
    {
        BundleFilesDialog d(kTorrent, files(), {1});
        auto *ok = d.findChild<QPushButton *>(QStringLiteral("bundleOk"));
        auto *none = d.findChild<QPushButton *>(QStringLiteral("bundleSelectNone"));
        auto *all = d.findChild<QPushButton *>(QStringLiteral("bundleSelectAll"));
        QVERIFY(ok && none && all);
        QVERIFY(ok->isEnabled());
        QCOMPARE(d.selectedIndexes(), QList<int>({1}));
        none->click();
        QVERIFY2(!ok->isEnabled(), "OK with no file ticked would ask for every file");
        tick(&d, 2);
        QVERIFY(ok->isEnabled());
        QCOMPARE(d.selectedIndexes(), QList<int>({2}));
        auto *tree = d.findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
        tree->topLevelItem(2)->setCheckState(0, Qt::Unchecked);
        QVERIFY(!ok->isEnabled());
        all->click();
        QVERIFY(ok->isEnabled());
        QCOMPARE(d.selectedIndexes(), QList<int>());
    }

    // pictures: the Search row with its mark and tool tip, the Transfers menu, the window; 100 and 150 %, two themes
    void pictures()
    {
        const QString dir = qEnvironmentVariable("MX_BUNDLE1_SHOTS");
        if (dir.isEmpty())
            QSKIP("MX_BUNDLE1_SHOTS not set");
        QDir().mkpath(dir);
        mockInsertDownload(m_app.core, insideTransfer(QStringLiteral("bundle1-pic"), 1));
        auto *tm = themes::Manager::instance();
        for (const QString &theme : {QStringLiteral("classic"), QStringLiteral("modern-dark")}) {
            QString why;
            QVERIFY2(tm->choose(theme, &why), qPrintable(why));
            for (double scale : {1.0, 1.5}) {
                setUiScale(scale);
                const QString tag = QStringLiteral("%1-%2").arg(theme).arg(int(scale * 100));
                MainWindow mw(m_app.core);
                mw.resize(S(1000), S(640));
                mw.show();
                QVERIFY(QTest::qWaitForWindowExposed(&mw));
                mw.showPage(QStringLiteral("search"));
                auto *sp = qobject_cast<SearchPage *>(mw.page(QStringLiteral("search")));
                SearchTab *tab = sp->newTab(true);
                tab->model()->applyHits({bundleHit(), insideHit(0), insideHit(1), plainHit()});
                QTest::qWait(60);
                MxListView *list = tab->list();
                QModelIndex vi;
                for (int r = 0; r < list->model()->rowCount(); ++r)
                    if (tab->model()->hitFor(list->mapToSource(list->model()->index(r, 0))).key == insideHit(1).key)
                        vi = list->model()->index(r, 0);
                QVERIFY(vi.isValid());
                QVERIFY(mw.grab().save(QDir(dir).filePath(tag + QStringLiteral("-search.png"))));
                const QRect cell = list->visualRect(vi.sibling(vi.row(), search::File));
                QToolTip::showText(list->viewport()->mapToGlobal(cell.center()),
                                   tab->model()->data(list->mapToSource(vi.sibling(vi.row(), search::File)), Qt::ToolTipRole).toString(),
                                   list->viewport());
                QTest::qWait(80);
                QWidget *tipw = nullptr;
                for (QWidget *w : QApplication::topLevelWidgets())
                    if (w->inherits("QTipLabel") && w->isVisible()) tipw = w;
                if (tipw)
                    QVERIFY(tipw->grab().save(QDir(dir).filePath(tag + QStringLiteral("-search-tip.png"))));
                QToolTip::hideText();
                list->selectionModel()->select(vi, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
                tab->showContextMenu(vi, list->viewport()->mapToGlobal(list->visualRect(vi).center()));
                QMenu *m = uib::openMenu();
                QVERIFY(m);
                QVERIFY(m->grab().save(QDir(dir).filePath(tag + QStringLiteral("-search-menu.png"))));
                uib::closeMenus();
                SearchTab::s_otherFilesHook = [&](BundleFilesDialog *d) {
                    d->show();
                    QTest::qWait(40);
                    d->grab().save(QDir(dir).filePath(tag + QStringLiteral("-select-files.png")));
                    return false;
                };
                tab->openOtherFiles(bundleHit().key, 1);
                SearchTab::s_otherFilesHook = nullptr;
                mw.showPage(QStringLiteral("transfers"));
                QTest::qWait(60);
                auto *tp = mw.findChild<TransfersPage *>();
                QMenu *tmenu = menuOnTransfer(tp, QStringLiteral("bundle1-pic"));
                QVERIFY(tmenu);
                QVERIFY(mw.grab().save(QDir(dir).filePath(tag + QStringLiteral("-transfers.png"))));
                QVERIFY(tmenu->grab().save(QDir(dir).filePath(tag + QStringLiteral("-transfers-menu.png"))));
                uib::closeMenus();
            }
        }
        setUiScale(1.0);
        QString why;
        tm->choose(QStringLiteral("classic"), &why);
    }
};

QTEST_MAIN(TstBundle1)
#include "tst_bundle1.moc"

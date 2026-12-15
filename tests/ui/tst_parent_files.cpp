// SPDX-License-Identifier: GPL-3.0-or-later
// [parent-files] "Files Of This Torrent..." / "Other Files Of This Torrent..." on every Search row and source row that is or
// comes from a torrent (a row per network: BitTorrent, a web index, Rats, the OctoMX network, eD2k with a torrent
// inside, a v2 link, a .torrent address), greyed when the torrent is certainly this one file, a sub menu for several
// torrents; the window opens at once and fetches (what is asked, Cancel, Try Again, the failure in plain words), fills
// in with the clicked file ticked (or says it is not there, nothing ticked, and no empty choice reaches a download),
// 10,000 files; Transfers. The demo core answers by hand (mockTorrentFiles: manual).
// MX_PARENT_SHOTS=<folder> keeps pictures of the window while it fetches, filled, and failed.
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QScopeGuard>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTranslator>
#include <QtTest/QtTest>
#include <QtWidgets/QLabel>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QTreeWidgetItemIterator>

#include "uib_helpers.h"
#include "ui/dialogs/simple_dialogs.h"
#include "ui/dialogs/torrent_files_window.h"
#include "ui/kit/core_text.h"
#include "ui/kit/list_view.h"
#include "ui/kit/translation.h"
#include "ui/models/search_model.h"
#include "ui/models/transfer_model.h"
#include "ui/pages/search_page.h"
#include "ui/pages/transfers_page.h"

using namespace mx;
using namespace mx::ui;

namespace {
const QByteArray kId = QByteArray::fromHex("1c9a2f5e8b7d6c4a3f2e1d0c9b8a7f6e5d4c3b2a");
const QByteArray kId2 = QByteArray::fromHex("2d8b3e6f9c0a1b2c3d4e5f60718293a4b5c6d7e8");
const QByteArray kV2 = QByteArray::fromHex("aa11bb22cc33dd44ee55ff6600778899aabbccddeeff00112233445566778899");
QString magnet(const QByteArray &id) { return QStringLiteral("magnet:?xt=urn:btih:%1&dn=Big+Buck+Bunny").arg(QString::fromLatin1(id.toHex())); }

SearchSource src(Net n, const QString &uri = QString())
{
    SearchSource s;
    s.net = n;
    s.uri = uri;
    if (n == Net::ED2K || n == Net::Overlay || n == Net::Gnutella) s.user = uib::user(QStringLiteral("Visitor%1").arg(int(n)), n);
    return s;
}

SearchHit hit(const QString &key, const QString &name, qint64 size, const QList<SearchSource> &sources)
{
    SearchHit h;
    h.key = key;
    h.fileName = name;
    h.size = size;
    h.sources = sources;
    for (const SearchSource &s : sources)
        if (!h.networks.contains(s.net)) h.networks << s.net;
    return h;
}

QList<BundleFile> files3()
{
    return {BundleFile{QStringLiteral("Big Buck Bunny/Big Buck Bunny.mkv"), 500000000, 0},
            BundleFile{QStringLiteral("Big Buck Bunny/poster.jpg"), 200000, 1},
            BundleFile{QStringLiteral("Big Buck Bunny/notes.txt"), 3000, 2}};
}

QList<int> ticked(BundleFilesDialog *d)
{
    QList<int> out;
    auto *tree = d->findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
    for (QTreeWidgetItemIterator it(tree); tree && *it; ++it)
        if ((*it)->checkState(0) == Qt::Checked && (*it)->data(0, Qt::UserRole).toInt() >= 0) out << (*it)->data(0, Qt::UserRole).toInt();
    std::sort(out.begin(), out.end());
    return out;
}
int leaves(BundleFilesDialog *d)
{
    int n = 0;
    auto *tree = d->findChild<QTreeWidget *>(QStringLiteral("bundleTree"));
    for (QTreeWidgetItemIterator it(tree); tree && *it; ++it)
        if ((*it)->data(0, Qt::UserRole).toInt() >= 0) ++n;
    return n;
}
QWidget *fetchPage(BundleFilesDialog *d) { return d->findChild<QWidget *>(QStringLiteral("torrentFilesFetching")); }
QString labelText(BundleFilesDialog *d, const char *name)
{
    auto *l = d->findChild<QLabel *>(QLatin1String(name));
    return l ? l->text() : QString();
}
bool okEnabled(BundleFilesDialog *d)
{
    auto *ok = d->findChild<QPushButton *>(QStringLiteral("bundleOk"));
    return ok && ok->isEnabled();
}
} // namespace

class TstParentFiles : public QObject {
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
            if (tab->model()->hitFor(list->mapToSource(vi)).key == key) return vi;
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
    static QAction *entry(QMenu *m) { return m ? m->findChild<QAction *>(QStringLiteral("actOtherFiles")) : nullptr; }
    MockTorrentFiles *mock() { return mockTorrentFiles(m_app.core); }
    int downloads() { return int(m_app.core->transfers()->downloads().size()); }
    void shot(QWidget *w, const QString &name)
    {
        const QString dir = qEnvironmentVariable("MX_PARENT_SHOTS");
        if (dir.isEmpty()) return;
        QDir().mkpath(dir);
        w->show();
        QTest::qWait(60);
        w->grab().save(QDir(dir).filePath(name + QStringLiteral(".png")));
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_app.start(m_dir.path() + QStringLiteral("/p"));
        QVERIFY(mock());
    }
    void cleanupTestCase() { m_app.stop(); }
    void init() { *mock()->manual = true; }
    void cleanup()
    {
        uib::closeMenus();
        SearchTab::s_otherFilesHook = nullptr;
        TransfersPage::s_otherFilesHook = nullptr;
        mock()->known->clear();
    }

    // one row per kind of row and network: which torrents, the clicked file, "itself"
    void parentTorrentsOf_data()
    {
        QTest::addColumn<SearchHit>("row");
        QTest::addColumn<int>("clicked");   // source index, -1 = the collapsed row
        QTest::addColumn<int>("count");
        QTest::addColumn<QByteArray>("btih");
        QTest::addColumn<bool>("itself");
        QTest::addColumn<int>("file");
        SearchSource bt = src(Net::BitTorrent, magnet(kId));
        SearchHit mixed = hit(QStringLiteral("m"), QStringLiteral("Big Buck Bunny.mkv"), 500000000, {src(Net::ED2K), bt});
        QTest::newRow("bt sub row of a mixed result") << mixed << 1 << 1 << kId << false << -1;
        QTest::newRow("collapsed mixed result") << mixed << -1 << 1 << kId << false << -1;
        QTest::newRow("its eD2k sub row (the file is in the torrent)") << mixed << 0 << 1 << kId << false << -1;
        SearchSource web = src(Net::Web, magnet(kId));
        web.extra.insert(QStringLiteral("providerName"), QStringLiteral("Index"));
        web.extra.insert(QStringLiteral("torrentUrl"), QStringLiteral("https://index.example/t.torrent"));
        QTest::newRow("web index") << hit(QStringLiteral("w"), QStringLiteral("Big Buck Bunny.mkv"), 500000000, {web}) << -1 << 1 << kId << true << -1;
        QTest::newRow("rats") << hit(QStringLiteral("r"), QStringLiteral("Big Buck Bunny"), 500000000, {src(Net::Rats, magnet(kId))}) << -1 << 1 << kId << true << -1;
        SearchSource ovl = src(Net::Overlay);
        FileHashes inner;
        inner.btih = kId;
        inner.btFileIndex = 2;
        ovl.extra.insert(QStringLiteral("hashes"), inner.toVariant());
        QTest::newRow("OctoMX source with a torrent's hashes") << hit(QStringLiteral("o"), QStringLiteral("notes.txt"), 3000, {ovl}) << -1 << 1 << kId << false << 2;
        SearchSource gnut = src(Net::Gnutella, magnet(kId));
        QTest::newRow("Gnutella source with a magnet") << hit(QStringLiteral("g"), QStringLiteral("x.bin"), 3000, {src(Net::ED2K), gnut}) << -1 << 1 << kId << false << -1;
        SearchSource inside = src(Net::BitTorrent);
        inside.extra.insert(QStringLiteral("innerOf"), QStringLiteral("btih:none"));
        inside.extra.insert(QStringLiteral("insideBundle"), QStringLiteral("Big Buck Bunny"));
        inside.extra.insert(QStringLiteral("hashes"), inner.toVariant());
        inside.extra.insert(QStringLiteral("btFileIndex"), 2);
        inside.extra.insert(QStringLiteral("bundleFiles"), 3);
        QTest::newRow("eD2k file inside a torrent") << hit(QStringLiteral("i"), QStringLiteral("notes.txt"), 3000, {src(Net::ED2K), inside}) << -1 << 1 << kId << false << 2;
        const QString v2 = QStringLiteral("magnet:?xt=urn:btmh:1220%1").arg(QString::fromLatin1(kV2.toHex()));
        QTest::newRow("v2 only link") << hit(QStringLiteral("v"), QStringLiteral("Big Buck Bunny"), 1, {src(Net::BitTorrent, v2)}) << -1 << 1 << QByteArray() << true << -1;
        SearchSource tonly = src(Net::Web);
        tonly.extra.insert(QStringLiteral("torrentUrl"), QStringLiteral("https://index.example/only.torrent"));
        QTest::newRow(".torrent address only") << hit(QStringLiteral("t"), QStringLiteral("Big Buck Bunny"), 1, {tonly}) << -1 << 1 << QByteArray() << true << -1;
        SearchHit bundle = hit(QStringLiteral("b"), QStringLiteral("Big Buck Bunny"), 500203000, {src(Net::BitTorrent)});
        bundle.isBundle = true;
        bundle.hashes.btih = kId;
        bundle.files = files3();
        QTest::newRow("the torrent's own row") << bundle << -1 << 1 << kId << true << -1;
        SearchHit own = hit(QStringLiteral("f"), QStringLiteral("poster.jpg"), 200000, {src(Net::ED2K)});
        own.hashes.btih = kId;
        own.hashes.btFileIndex = 1;
        QTest::newRow("its own identity only") << own << -1 << 1 << kId << false << 1;
        QTest::newRow("several torrents") << hit(QStringLiteral("s"), QStringLiteral("Big Buck Bunny.mkv"), 500000000,
                                                  {src(Net::ED2K), bt, src(Net::BitTorrent, magnet(kId2))})
                                          << -1 << 2 << kId << false << -1;
        QTest::newRow("plain eD2k") << hit(QStringLiteral("p"), QStringLiteral("x.bin"), 3000, {src(Net::ED2K)}) << -1 << 0 << QByteArray() << false << -1;
    }
    void parentTorrentsOf()
    {
        QFETCH(SearchHit, row);
        QFETCH(int, clicked);
        QFETCH(int, count);
        QFETCH(QByteArray, btih);
        QFETCH(bool, itself);
        QFETCH(int, file);
        SearchTab *tab = searchTab({row});
        QVERIFY(tab);
        const QList<SearchTab::ParentTorrent> p =
            SearchTab::parentTorrentsOf(tab->model(), row, clicked >= 0 ? row.sources.at(clicked) : SearchSource());
        QCOMPARE(int(p.size()), count);
        if (!count) return;
        QCOMPARE(p.first().ask.hashes.btih, btih);
        QCOMPARE(p.first().itself, itself);
        QCOMPARE(p.first().file, file);
        if (btih.isEmpty()) QVERIFY(!p.first().ask.btmh.isEmpty() || !p.first().ask.torrentUrls.isEmpty());
        // the menu has the entry exactly then
        QMenu *m = menuOn(tab, rowOf(tab, row.key));
        QVERIFY(m);
        QCOMPARE(entry(m) != nullptr, clicked >= 0 ? true : count > 0);
    }

    // the texts: the torrent itself, a file of it, greyed when the torrent is this one file, several torrents
    void menuTexts()
    {
        SearchHit bundle = hit(QStringLiteral("b1"), QStringLiteral("Big Buck Bunny"), 500203000, {src(Net::BitTorrent, magnet(kId))});
        bundle.isBundle = true;
        bundle.hashes.btih = kId;
        SearchHit file = hit(QStringLiteral("f1"), QStringLiteral("Big Buck Bunny.mkv"), 500000000, {src(Net::ED2K), src(Net::BitTorrent, magnet(kId2))});
        SearchHit two = hit(QStringLiteral("t1"), QStringLiteral("Big Buck Bunny.mkv"), 500000000,
                            {src(Net::ED2K), src(Net::BitTorrent, magnet(kId)), src(Net::Web, magnet(kId2))});
        SearchTab *tab = searchTab({bundle, file, two});
        QAction *a = entry(menuOn(tab, rowOf(tab, bundle.key)));
        QVERIFY(a);
        QCOMPARE(a->text(), QStringLiteral("Files Of This Torrent..."));
        a = entry(menuOn(tab, rowOf(tab, file.key)));
        QVERIFY(a);
        QCOMPARE(a->text(), QStringLiteral("Other Files Of This Torrent..."));
        QVERIFY(a->isEnabled());
        QVERIFY(!a->statusTip().isEmpty());
        mock()->known->insert(kId2, {BundleFile{QStringLiteral("Big Buck Bunny.mkv"), 500000000, 0}});
        a = entry(menuOn(tab, rowOf(tab, file.key)));
        QVERIFY(a);
        QVERIFY(!a->isEnabled());
        QCOMPARE(a->toolTip().replace(QLatin1Char('\n'), QLatin1Char(' ')), QStringLiteral("The torrent \"Big Buck Bunny\" holds this one file only: it has no other files."));
        mock()->known->clear();
        QMenu *m = menuOn(tab, rowOf(tab, two.key));
        QAction *sub = entry(m);
        QVERIFY(sub && sub->menu());
        QCOMPARE(sub->text(), QStringLiteral("Other Files Of This Torrent"));
        const QList<QAction *> each = sub->menu()->actions();
        QCOMPARE(each.size(), 2);
        QCOMPARE(each.at(0)->text(), QStringLiteral("Big Buck Bunny (477 MB)"));   // the torrent's row in the search
        QCOMPARE(each.at(1)->text(), QStringLiteral("Big Buck Bunny"));   // its name in the link, its size not known
        for (QAction *x : each) QVERIFY(x->isEnabled());
    }

    // the window opens at once and fetches; the list fills in with the clicked file ticked; OK downloads the ticked files
    void windowOpensAtOnceAndFills()
    {
        SearchHit row = hit(QStringLiteral("w1"), QStringLiteral("poster.jpg"), 200000, {src(Net::ED2K), src(Net::BitTorrent, magnet(kId))});
        SearchTab *tab = searchTab({row});
        QAction *a = entry(menuOn(tab, rowOf(tab, row.key)));
        QVERIFY(a);
        const int before = downloads();
        qint64 openedMs = -1;
        QStringList asked;
        bool okWhileFetching = true;
        QList<int> shown;
        QString intro;
        DownloadRequest got;
        SearchTab::s_otherFilesHook = [&](BundleFilesDialog *d) {
            QWidget *page = fetchPage(d);
            if (!page || page->isHidden()) return false;
            QTest::qWait(30);
            asked << labelText(d, "torrentFilesStatus") << labelText(d, "torrentFilesAsked");
            intro = labelText(d, "bundleIntro");
            okWhileFetching = okEnabled(d);
            shot(d, QStringLiteral("parent-files-fetching"));
            const quint32 t = mock()->lastTicket;
            emit m_app.core->search()->torrentFilesReady(t, QStringLiteral("Big Buck Bunny"), files3());
            QTest::qWait(30);
            if (!page->isHidden()) return false;
            shown = ticked(d);
            shot(d, QStringLiteral("parent-files-filled"));
            return true;
        };
        QElapsedTimer clock;
        clock.start();
        a->trigger();
        openedMs = clock.elapsed();
        QVERIFY2(!asked.isEmpty(), "the window did not open in the fetching state");
        QVERIFY2(openedMs < 2000, qPrintable(QString::number(openedMs)));
        QCOMPARE(asked.at(0), QStringLiteral("Fetching the file list..."));
        QVERIFY2(asked.at(1).contains(QStringLiteral("Rats users who know this torrent")), qPrintable(asked.at(1)));
        QVERIFY2(asked.at(1).contains(QStringLiteral("The BitTorrent swarm")), qPrintable(asked.at(1)));
        QCOMPARE(intro, QStringLiteral("Fetching the file list of the torrent \"Big Buck Bunny\"..."));   // its name in the magnet link
        QVERIFY2(!okWhileFetching, "OK while the list is not there");
        QCOMPARE(shown, QList<int>({1}));
        QCOMPARE(mock()->lastTicket != 0, true);
        QTRY_COMPARE(downloads(), before + 1);
        const TransferInfo t = m_app.core->transfers()->downloads().last();
        QCOMPARE(t.hashes.btih, kId);
    }

    // a web index names some files of a torrent, without their numbers (index -1): no list to choose from. The window
    // fetches the real one and ticks the clicked file in it; a part list of one file does not say "this one file only";
    // Download on the torrent's row opens no window with it and starts the torrent (its files are asked for later)
    void partListIsNoFileList()
    {
        const QByteArray id4 = QByteArray::fromHex("4fad508190a2b3c4d5e6f708192a3b4c5d6e7f80");
        SearchHit bundle = hit(QStringLiteral("p1"), QStringLiteral("Big Buck Bunny pack"), 500203000, {src(Net::Web, magnet(id4))});
        bundle.isBundle = true;
        bundle.hashes.btih = id4;
        SearchHit row = hit(QStringLiteral("p2"), QStringLiteral("poster.jpg"), 200000, {src(Net::ED2K), src(Net::BitTorrent, magnet(id4))});
        const QList<BundleFile> some{BundleFile{QStringLiteral("poster.jpg"), 200000, -1}, BundleFile{QStringLiteral("Big Buck Bunny.mkv"), 500000000, -1}};
        for (int named = 1; named <= 2; ++named) {
            bundle.files = some.mid(0, named);
            SearchTab *tab = searchTab({bundle, row});
            QAction *a = entry(menuOn(tab, rowOf(tab, row.key)));
            QVERIFY(a);
            QVERIFY2(a->isEnabled(), "a part list of one file was read as the whole torrent");
            bool fetching = false;
            QList<int> shown;
            QString intro;
            SearchTab::s_otherFilesHook = [&](BundleFilesDialog *d) {
                QWidget *page = fetchPage(d);
                fetching = page && !page->isHidden();
                if (!fetching) return false;
                QTest::qWait(20);
                emit m_app.core->search()->torrentFilesReady(mock()->lastTicket, QStringLiteral("Big Buck Bunny"), files3());
                QTest::qWait(20);
                shown = ticked(d);
                intro = labelText(d, "bundleIntro");
                return false;
            };
            a->trigger();
            QVERIFY2(fetching, "the window showed the part list");
            QCOMPARE(shown, QList<int>({1}));
            QVERIFY2(!intro.contains(QStringLiteral("not in this list")), qPrintable(intro));
            if (named < 2) continue;
            const int before = downloads();
            bool window = false;
            QTimer look;
            connect(&look, &QTimer::timeout, this, [&window] {
                if (auto *d = qobject_cast<BundleFilesDialog *>(QApplication::activeModalWidget())) {
                    window = true;
                    d->reject();
                }
            });
            look.start(20);
            tab->downloadIndex(rowOf(tab, bundle.key));
            QVERIFY2(!window, "Download offered files without numbers to choose from");
            QTRY_COMPARE(downloads(), before + 1);
        }
    }

    // no answer: the reason in plain words and Try Again (a new fetch); Cancel stops the fetch and asks for nothing
    void failedTryAgainCancel()
    {
        SearchHit row = hit(QStringLiteral("x1"), QStringLiteral("Big Buck Bunny.mkv"), 500000000, {src(Net::ED2K), src(Net::BitTorrent, magnet(kId))});
        SearchTab *tab = searchTab({row});
        const int before = downloads();
        QString status, reason;
        bool retryShown = false;
        quint32 first = 0, second = 0;
        SearchTab::s_otherFilesHook = [&](BundleFilesDialog *d) {
            QTest::qWait(20);
            first = mock()->lastTicket;
            emit m_app.core->search()->torrentFilesFailed(first, QStringLiteral("No peer of the swarm sent the file list within 120 s."));
            QTest::qWait(20);
            status = labelText(d, "torrentFilesStatus");
            reason = labelText(d, "torrentFilesAsked");
            auto *retry = d->findChild<QPushButton *>(QStringLiteral("torrentFilesRetry"));
            retryShown = retry && !retry->isHidden();
            shot(d, QStringLiteral("parent-files-failed"));
            if (retry) retry->click();
            QTest::qWait(20);
            second = mock()->lastTicket;
            return false;   // Cancel
        };
        QAction *a = entry(menuOn(tab, rowOf(tab, row.key)));
        QVERIFY(a);
        a->trigger();
        QCOMPARE(status, QStringLiteral("The file list could not be fetched."));
        QCOMPARE(reason, QStringLiteral("No peer of the swarm sent the file list within 120 s."));
        QVERIFY(retryShown);
        QVERIFY(second != first && second != 0);
        QTRY_VERIFY(mock()->cancelled.contains(second));   // the window went: the fetch stops
        QCOMPARE(downloads(), before);
    }

    // the clicked file is not in the list: nothing ticked, the window says so, OK greyed, and even a forced OK downloads
    // nothing (an empty choice never means "every file")
    void notFoundNothingTicked()
    {
        // a torrent no other function downloads (a download of it in the list would hide a second one)
        const QByteArray id3 = QByteArray::fromHex("3e9c4f708d1b2c3d4e5f60718293a4b5c6d7e8f9");
        SearchHit row = hit(QStringLiteral("n1"), QStringLiteral("Big Buck Bunny trailer.mkv"), 123456, {src(Net::ED2K), src(Net::BitTorrent, magnet(id3))});
        SearchTab *tab = searchTab({row});
        const int before = downloads();
        QList<int> shown{99};
        QString intro;
        bool ok = true;
        SearchTab::s_otherFilesHook = [&](BundleFilesDialog *d) {
            QTest::qWait(10);
            emit m_app.core->search()->torrentFilesReady(mock()->lastTicket, QStringLiteral("Big Buck Bunny"), files3());
            QTest::qWait(20);
            shown = ticked(d);
            intro = labelText(d, "bundleIntro");
            ok = okEnabled(d);
            return true;   // as if OK were pressed
        };
        QAction *a = entry(menuOn(tab, rowOf(tab, row.key)));
        QVERIFY(a);
        a->trigger();
        QCOMPARE(shown, QList<int>());
        QVERIFY2(intro.endsWith(QStringLiteral("The file you chose is not in this list, so nothing is ticked.")), qPrintable(intro));
        QVERIFY(!ok);
        QTest::qWait(50);
        QCOMPARE(downloads(), before);
    }

    // 10,000 files: the list fills in quickly
    void tenThousandFiles()
    {
        QList<BundleFile> many;
        for (int i = 0; i < 10000; ++i)
            many << BundleFile{QStringLiteral("Big Buck Bunny/frames/%1/frame%2.png").arg(i / 500).arg(i), 1000 + i, i};
        SearchHit row = hit(QStringLiteral("k1"), QStringLiteral("frame7777.png"), 1000 + 7777, {src(Net::ED2K), src(Net::BitTorrent, magnet(kId))});
        SearchTab *tab = searchTab({row});
        qint64 fillMs = -1;
        int n = 0;
        QList<int> shown;
        SearchTab::s_otherFilesHook = [&](BundleFilesDialog *d) {
            QElapsedTimer c;
            c.start();
            emit m_app.core->search()->torrentFilesReady(mock()->lastTicket, QStringLiteral("Big Buck Bunny"), many);
            fillMs = c.elapsed();
            n = leaves(d);
            shown = ticked(d);
            return false;
        };
        QAction *a = entry(menuOn(tab, rowOf(tab, row.key)));
        QVERIFY(a);
        a->trigger();
        qInfo() << "10,000 files filled in" << fillMs << "ms";
        QCOMPARE(n, 10000);
        QCOMPARE(shown, QList<int>({7777}));
        QVERIFY2(fillMs < 3000, qPrintable(QString::number(fillMs)));
    }

    // [parent-files] the reasons and the lines of what is asked, with their values filled in, show in the language of
    // the program: the sentence translated, a value of someone else (a host) as it is, a reason of ours inside a reason
    // translated too. A test translator marks every core text it translates with "XX ".
    void reasonsInAnotherLanguage()
    {
        class MarkTranslator : public QTranslator {
        public:
            QString translate(const char *context, const char *source, const char *, int n) const override
            {
                if (n >= 0 || !source || qstrcmp(context, "CoreText") != 0) return QString();
                return QStringLiteral("XX ") + QString::fromUtf8(source);
            }
            bool isEmpty() const override { return false; }
        } marks;
        QVERIFY(translation::setLanguage(QStringLiteral("pseudo")));
        QCoreApplication::installTranslator(&marks);
        coretext::clearCache();
        auto restore = qScopeGuard([&] {
            QCoreApplication::removeTranslator(&marks);
            translation::setLanguage(QStringLiteral("en"));
            coretext::clearCache();
        });
        SearchHit row = hit(QStringLiteral("l1"), QStringLiteral("Big Buck Bunny.mkv"), 500000000, {src(Net::ED2K), src(Net::BitTorrent, magnet(kId))});
        SearchTab *tab = searchTab({row});
        // as the core and the BitTorrent plugin write them (src/core/torrent_file_lists.cpp, src/net/bt/bt_probe.cpp)
        const QStringList reasons = {
            QStringLiteral("No peer of the swarm sent the file list within 120 s."),
            QStringLiteral("The .torrent file could not be fetched: not a .torrent file"),
            QStringLiteral("BitTorrent does not run (BitTorrent is not connected.), so the swarm is not asked."),
        };
        const QStringList shownReasons = {
            QStringLiteral("XX No peer of the swarm sent the file list within 120 s."),
            QStringLiteral("XX The .torrent file could not be fetched: XX not a .torrent file"),
            QStringLiteral("XX BitTorrent does not run (XX BitTorrent is not connected.), so the swarm is not asked."),
        };
        for (int i = 0; i < reasons.size(); ++i) {
            QString asked, failed;
            SearchTab::s_otherFilesHook = [&](BundleFilesDialog *d) {
                const quint32 t = mock()->lastTicket;
                emit m_app.core->search()->torrentFilesProgress(
                    t, {QStringLiteral("The .torrent file at index.example"), QStringLiteral("Rats users who know this torrent")});
                asked = labelText(d, "torrentFilesAsked");
                emit m_app.core->search()->torrentFilesFailed(t, reasons.at(i));
                failed = labelText(d, "torrentFilesAsked");
                return false;
            };
            QAction *a = entry(menuOn(tab, rowOf(tab, row.key)));
            QVERIFY(a);
            a->trigger();
            QVERIFY2(asked.contains(QStringLiteral("XX The .torrent file at index.example")), qPrintable(asked));
            QVERIFY2(asked.contains(QStringLiteral("XX Rats users who know this torrent")), qPrintable(asked));
            QCOMPARE(failed, shownReasons.at(i));
        }
    }

    // Transfers: a download whose file has a torrent's info hash has the entry; the window fetches; OK asks for the torrent
    void transfersEntry()
    {
        m_app.mw->showPage(QStringLiteral("transfers"));
        auto *tp = m_app.mw->findChild<TransfersPage *>();
        QVERIFY(tp);
        TransferInfo t;
        t.id = QStringLiteral("pf-t");
        t.name = QStringLiteral("poster.jpg");
        t.size = 200000;
        t.done = 200000;
        t.state = TransferState::Completed;
        t.hashes.btih = kId;
        t.hashes.btFileIndex = 1;
        mockInsertDownload(m_app.core, t);
        QList<int> shown;
        bool fetched = false;
        TransfersPage::s_otherFilesHook = [&](BundleFilesDialog *d) {
            fetched = fetchPage(d) && !fetchPage(d)->isHidden();
            emit m_app.core->search()->torrentFilesReady(mock()->lastTicket, QStringLiteral("Big Buck Bunny"), files3());
            QTest::qWait(20);
            shown = ticked(d);
            return false;
        };
        QMenu menu;
        tp->addTorrentFilesEntry(&menu, t, 1);
        QAction *a = entry(&menu);
        QVERIFY(a);
        QCOMPARE(a->text(), QStringLiteral("Other Files Of This Torrent..."));
        a->trigger();
        QVERIFY(fetched);
        QCOMPARE(shown, QList<int>({1}));
        // a download of no torrent has none
        TransferInfo plain = t;
        plain.hashes = FileHashes();
        QMenu none;
        tp->addTorrentFilesEntry(&none, plain, 1);
        QVERIFY(!entry(&none));
    }
};

QTEST_MAIN(TstParentFiles)
#include "tst_parent_files.moc"

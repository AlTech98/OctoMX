// SPDX-License-Identifier: GPL-3.0-or-later
// [search-1] The Search page's list with batches of results: the path of search-1 against the path before it.
//
// sameAsOneByOne: one stream of results (a SearchMerger as the core has it: new files, more users of a file, copies on
// other networks merged by name and size, folders) is given in batches to two lists: SearchModel, SearchProxy and
// MxListView as the Search page builds them, one applying a big batch in one layout change (search-1), one row by
// row as before (setLayoutBatchMin with a very large number). Sorted by a column, with a filter typed: after every
// batch both show the same rows, in the same order of the sort column (rows with the same value may stand in another
// order among themselves: the old path placed them by when they came), hide the same rows and source rows and count
// the same. At the end the filter that looked only at what came (search-1) agrees with a walk over every row.
//
// layoutsPerBatch: the number of times the proxy places its rows again stays one per batch, not one per row (taking
// the batching out fails it).
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>

#include <random>

#include "core/search_merge.h"
#include "fake_plugin.h"
#include "ui/kit/list_view.h"
#include "ui/kit/theme.h"
#include "ui/models/roles.h"
#include "ui/models/search_model.h"

using namespace mx;
using namespace mx::ui;
using mx::test::FakePlugin;

namespace {

constexpr qint64 MB = 1024 * 1024;

QByteArray bytes(quint32 seed, int n)
{
    QByteArray b(n, '\0');
    quint32 x = seed * 2654435761u + 977u;
    for (int i = 0; i < n; ++i) {
        x = x * 1103515245u + 12345u;
        b[i] = char(x >> 24);
    }
    return b;
}

// the core's side: a merger and what changed since the last batch
struct Feed {
    SearchMerger merger;
    std::mt19937 rng;
    QStringList changed, removed;
    explicit Feed(quint32 seed) : rng(seed) {}
    int pick(int n) { return int(rng() % quint32(n)); }

    void addOne(int files)
    {
        const int f = pick(files);
        static const QStringList shows = {QStringLiteral("Sample Show"), QStringLiteral("Big Buck Bunny"), QStringLiteral("Sintel"),
                                          QStringLiteral("Ubuntu 24.04 desktop amd64"), QStringLiteral("Debian 12 netinst")};
        static const QStringList tags = {QStringLiteral("720p"), QStringLiteral("1080p"), QStringLiteral("480p x264")};
        const QString name = QStringLiteral("%1 part %2 %3.mkv").arg(shows.at(f % shows.size())).arg(f).arg(tags.at((f / 5) % tags.size()));
        const qint64 size = 350 * MB + qint64(f) * 7919;
        const int kind = pick(10);
        SearchHit h;
        if (kind < 5) {
            FileHashes x;
            x.ed2k = bytes(quint32(f + 1), 16);
            h = FakePlugin::makeHit(name, size, x, pick(2) ? Net::ED2K : Net::Kad, QStringLiteral("peer%1").arg(pick(300)));
            h.sources[0].freeSlots = pick(3);
        } else if (kind < 8) {
            FileHashes x;
            x.sha1 = bytes(quint32(f + 1000), 20);
            h = FakePlugin::makeHit(QString(name).replace(QLatin1Char(' '), QLatin1Char('.')), size, x, Net::Gnutella,
                                    QStringLiteral("peer%1").arg(pick(300)));
        } else {
            FileHashes x;
            x.btih = bytes(quint32(f + 5000), 20);
            h = FakePlugin::makeHit(name, size, x, Net::BitTorrent);
            h.sources[0].user = UserRef();
            h.sources[0].uri = QStringLiteral("magnet:?xt=urn:btih:") + QString::fromLatin1(x.btih.toHex());
            h.sources[0].seeds = pick(50);
            h.sources[0].peers = pick(20);
        }
        const SearchMerger::Result r = merger.add(h, true);
        for (const QString &k : r.removedKeys) {
            removed << k;
            changed.removeAll(k);
        }
        if (r.index >= 0 && !changed.contains(merger.hits().at(r.index).key)) changed << merger.hits().at(r.index).key;
        for (const QString &k : r.changedKeys)
            if (!changed.contains(k)) changed << k;
    }
    QList<SearchHit> take(QStringList *gone)
    {
        QList<SearchHit> out;
        for (const QString &k : std::as_const(changed)) {
            const int i = merger.indexOfKey(k);
            if (i >= 0) out << merger.hits().at(i);
        }
        changed.clear();
        *gone = removed;
        removed.clear();
        return out;
    }
};

// one list as the Search page builds it
struct List {
    SearchModel model;
    SearchProxy proxy;
    MxListView view;
    explicit List(bool oneByOne)
    {
        if (oneByOne)
            model.setLayoutBatchMin(std::numeric_limits<int>::max());
        proxy.setSourceModel(&model);
        view.setTreeMode(true);
        view.setModel(&proxy);
        view.setFilterColumns({search::File, search::User, search::Network, search::Status});
        view.setSortingEnabled(true);
        view.resize(900, 500);
    }
    void apply(const QList<SearchHit> &hits, const QStringList &gone)
    {
        if (!gone.isEmpty())
            model.removeHits(gone);
        model.applyHits(hits);
    }
    QString keyAt(int r) const { return proxy.index(r, 0).data(IdRole).toString(); }
    QString sortValue(int r, int column) const { return proxy.index(r, column).data(SortRole).toString(); }
    // what the list shows: per row its key, hidden or not, and the source rows it shows
    QMap<QString, QString> shown() const
    {
        QMap<QString, QString> out;
        for (int r = 0; r < proxy.rowCount(); ++r) {
            const QModelIndex i = proxy.index(r, 0);
            QStringList kids;
            if (!view.isRowHidden(r, QModelIndex()))
                for (int c = 0; c < proxy.rowCount(i); ++c)
                    if (!view.isRowHidden(c, i))
                        kids << proxy.index(c, search::User, i).data().toString() + QLatin1Char('/') + proxy.index(c, search::Network, i).data().toString();
            kids.sort();
            out.insert(keyAt(r), view.isRowHidden(r, QModelIndex()) ? QStringLiteral("hidden") : kids.join(QLatin1Char(',')));
        }
        return out;
    }
};

} // namespace

class TstSearchBatch : public QObject {
    Q_OBJECT
private slots:
    void sameAsOneByOne_data()
    {
        QTest::addColumn<quint32>("seed");
        QTest::addColumn<int>("column");
        QTest::addColumn<int>("order");
        QTest::addColumn<QString>("filter");
        QTest::addColumn<bool>("availableOnTop");
        QTest::addRow("peers, 720p") << 1u << int(search::Peers) << int(Qt::DescendingOrder) << QStringLiteral("720p") << false;
        QTest::addRow("file, -1080p") << 2u << int(search::File) << int(Qt::AscendingOrder) << QStringLiteral("-1080p") << false;
        QTest::addRow("size, ed2k, available on top") << 3u << int(search::Size) << int(Qt::DescendingOrder) << QStringLiteral("ed2k") << true;
        QTest::addRow("user, no filter") << 4u << int(search::User) << int(Qt::DescendingOrder) << QString() << false;
        QTest::addRow("status, sample") << 5u << int(search::Status) << int(Qt::AscendingOrder) << QStringLiteral("sample") << true;
    }
    void sameAsOneByOne()
    {
        QFETCH(quint32, seed);
        QFETCH(int, column);
        QFETCH(int, order);
        QFETCH(QString, filter);
        QFETCH(bool, availableOnTop);
        Feed feed(seed);
        List now(false), before(true);
        for (List *l : {&now, &before}) {
            l->proxy.setAvailableOnTop(availableOnTop);
            l->view.sortByColumn(column, Qt::SortOrder(order));
            if (!filter.isEmpty())
                l->view.setFilterText(filter);
        }
        int batches = 0, rowsCompared = 0;
        // an ordinary search (a few hundred rows in batches of every size) and then a big one
        for (int b = 0; b < 40; ++b) {
            const int n = b < 20 ? 1 + feed.pick(60) : 50 + feed.pick(400);
            for (int i = 0; i < n; ++i)
                feed.addOne(b < 20 ? 300 : 1500);
            QStringList gone;
            const QList<SearchHit> hits = feed.take(&gone);
            now.apply(hits, gone);
            before.apply(hits, gone);
            QTRY_VERIFY(!now.view.filterPending() && !before.view.filterPending());
            ++batches;
            QCOMPARE(now.proxy.rowCount(), before.proxy.rowCount());
            // the same order of the sort column; the rows with one value as a set
            QStringList groupNow, groupBefore;
            QString value;
            for (int r = 0; r <= now.proxy.rowCount(); ++r) {
                const bool end = r == now.proxy.rowCount();
                const QString v = end ? QString() : now.sortValue(r, column);
                if (!end)
                    QCOMPARE(before.sortValue(r, column), now.sortValue(r, column));
                if (end || v != value) {
                    groupNow.sort();
                    groupBefore.sort();
                    QCOMPARE(groupNow, groupBefore);
                    groupNow.clear();
                    groupBefore.clear();
                    value = v;
                }
                if (!end) {
                    groupNow << now.keyAt(r);
                    groupBefore << before.keyAt(r);
                    ++rowsCompared;
                }
            }
            QCOMPARE(now.shown(), before.shown());
            QCOMPARE(now.view.filterMatches(), before.view.filterMatches());
            QCOMPARE(now.view.filterTotal(), before.view.filterTotal());
        }
        // the filter that looked at what came agrees with a walk over every row
        const QMap<QString, QString> incremental = now.shown();
        const int matches = now.view.filterMatches();
        if (!filter.isEmpty()) {
            now.view.setFilterText(filter);
            QCOMPARE(now.shown(), incremental);
            QCOMPARE(now.view.filterMatches(), matches);
        }
        qInfo("%d batches, %d rows at the end, %d rows compared, %d shown", batches, now.proxy.rowCount(), rowsCompared, matches);
        QVERIFY(now.proxy.rowCount() > 500);
    }

    void layoutsPerBatch()
    {
        Feed feed(11);
        List list(false);
        list.view.sortByColumn(search::Peers, Qt::DescendingOrder);
        list.view.setFilterText(QStringLiteral("720p"));
        // 2,000 rows first
        for (int i = 0; i < 4000; ++i)
            feed.addOne(2000);
        QStringList gone;
        list.apply(feed.take(&gone), gone);
        QSignalSpy layouts(&list.proxy, &QAbstractItemModel::layoutChanged);
        QSignalSpy inserts(&list.proxy, &QAbstractItemModel::rowsInserted);
        int batches = 0, rows = 0;
        for (int b = 0; b < 20; ++b) {
            for (int i = 0; i < 300; ++i)
                feed.addOne(2500);
            const QList<SearchHit> hits = feed.take(&gone);
            rows += int(hits.size());
            list.apply(hits, gone);
            ++batches;
        }
        qInfo("%d batches of %d rows in all: the proxy placed its rows %lld times, inserted %lld times", batches, rows,
              qint64(layouts.count()), qint64(inserts.count()));
        QVERIFY(rows > 2000);
        // one layout change per batch (one by one: one per row whose number of users changed, and one insert per new row)
        QVERIFY2(layouts.count() <= batches * 2, qPrintable(QString::number(layouts.count())));
        QVERIFY2(inserts.count() <= batches * 2, qPrintable(QString::number(inserts.count())));
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstSearchBatch t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_search_batch.moc"

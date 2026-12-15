// SPDX-License-Identifier: GPL-3.0-or-later
// [search-1] The search merger with many results: the same rows as before search-1, at a cost per hit that does not
// grow with the list.
//
// sameAsBefore: one stream of hits (plain files of several networks, copies by name and size, folder torrents with
// and without file lists whose inner files are files of the list, torrents of one file, Soulseek files, file lists
// that come later, rows removed, a full list) goes into two mergers: the one of today and one that runs relinkAll()
// after every hit and looks every row over for bundlesWorthFileList(), as before search-1 (setRelinkAlways). After
// every step both hold the same rows in the same order (keys, names, sizes, hashes, sources with every extra, file
// lists, inner matches), give the same answer and ask for the same file lists.
//
// workPerHit: 20,000 rows and 40,000 hits; the rows relinkAll() and bundlesWorthFileList() look at stay a few per
// hit (before: every row for every hit). Running relinkAll() after every hit again fails it.
#include <QtTest/QtTest>

#include <random>

#include "core/search_merge.h"
#include "fake_plugin.h"

using namespace mx;
using mx::test::FakePlugin;

namespace {

constexpr qint64 MB = 1024 * 1024;

QByteArray bytes(quint32 seed, int n)
{
    QByteArray b(n, '\0');
    quint32 x = seed * 2654435761u + 12345u;
    for (int i = 0; i < n; ++i) {
        x = x * 1103515245u + 12345u;
        b[i] = char(x >> 24);
    }
    return b;
}

// one row of the comparison: everything a row shows or is downloaded from
QString describe(const SearchHit &h)
{
    QStringList s;
    s << h.key << h.fileName << QString::number(h.size) << QString::number(int(h.isBundle)) << h.suspect
      << QString::fromLatin1(h.hashes.ed2k.toHex()) << QString::fromLatin1(h.hashes.sha1.toHex())
      << QString::fromLatin1(h.hashes.btih.toHex()) << QString::number(h.hashes.btFileIndex) << QString::number(int(h.type));
    for (const BundleFile &f : h.files)
        s << QStringLiteral("file:%1:%2:%3").arg(f.path).arg(f.size).arg(f.index);
    for (const SearchSource &src : h.sources) {
        QStringList ex;
        for (auto it = src.extra.constBegin(); it != src.extra.constEnd(); ++it)
            ex << it.key() + QLatin1Char('=') + it.value().toString()
                      + (it.value().typeId() == QMetaType::QVariantMap ? QString::number(it.value().toMap().size()) : QString());
        s << QStringLiteral("src:%1:%2:%3:%4:%5:%6").arg(int(src.net)).arg(src.user.key(), src.uri).arg(src.seeds).arg(src.peers).arg(ex.join(QLatin1Char(',')));
    }
    for (const SearchHit::InnerMatch &m : h.innerMatches) {
        QStringList nets;
        for (Net n : m.networks) nets << QString::number(int(n));
        s << QStringLiteral("inner:%1:%2:%3:%4:%5:%6").arg(m.file).arg(m.path).arg(m.size).arg(m.rowKey, nets.join(QLatin1Char('/'))).arg(m.sources.size());
    }
    return s.join(QLatin1Char('|'));
}

QStringList describeAll(const SearchMerger &m)
{
    QStringList out;
    for (const SearchHit &h : m.hits())
        out << describe(h);
    return out;
}

// the stream: a few dozen titles, each a plain file, copies on other networks, folders holding it
struct Stream {
    std::mt19937 rng;
    explicit Stream(quint32 seed) : rng(seed) {}
    int pick(int n) { return int(rng() % quint32(n)); }

    QString title(int t) const
    {
        static const QStringList shows = {QStringLiteral("Sample Show"), QStringLiteral("Big Buck Bunny"), QStringLiteral("Sintel"),
                                          QStringLiteral("Tears of Steel"), QStringLiteral("Elephants Dream"), QStringLiteral("Cosmos Laundromat")};
        return QStringLiteral("%1 S01E%2 720p").arg(shows.at(t % shows.size())).arg(t / shows.size() + 1, 2, 10, QLatin1Char('0'));
    }
    qint64 sizeOf(int t) const { return 300 * MB + qint64(t) * 7919; }
    QList<BundleFile> folderFiles(int t, int folder) const
    {
        QList<BundleFile> f;
        f << BundleFile{title(t) + QStringLiteral("/") + title(t) + QStringLiteral(".mkv"), sizeOf(t), 0};
        f << BundleFile{title(t) + QStringLiteral("/sample.mkv"), 20 * MB + folder, 1};
        f << BundleFile{title(t) + QStringLiteral("/subs.srt"), 40000, 2};
        if (folder % 2) f << BundleFile{title(t) + QStringLiteral("/extra ") + title((t + 1) % 60) + QStringLiteral(".mkv"), sizeOf((t + 1) % 60), 3};
        return f;
    }
    QByteArray btihOf(int t, int folder) const { return bytes(quint32(t * 31 + folder + 7000), 20); }

    SearchHit next(int *setFilesFor, QByteArray *btih, QList<BundleFile> *files)
    {
        *setFilesFor = -1;
        const int t = pick(60);
        const QString user = QStringLiteral("peer%1").arg(pick(400));
        const int kind = pick(100);
        if (kind < 30) {   // the file on eD2k / Kad
            FileHashes h;
            h.ed2k = bytes(quint32(t + 1), 16);
            SearchHit x = FakePlugin::makeHit(title(t) + QStringLiteral(".mkv"), sizeOf(t), h, pick(2) ? Net::ED2K : Net::Kad, user);
            x.sources[0].freeSlots = pick(3);
            return x;
        }
        if (kind < 45) {   // the file on Gnutella (another hash kind: merged by name and size)
            FileHashes h;
            h.sha1 = bytes(quint32(t + 500), 20);
            return FakePlugin::makeHit(title(t).replace(QLatin1Char(' '), QLatin1Char('.')) + QStringLiteral(".mkv"), sizeOf(t), h, Net::Gnutella, user);
        }
        if (kind < 52) {   // Soulseek: no hashes
            SearchHit x = FakePlugin::makeHit(title(t) + QStringLiteral(".mkv"), sizeOf(t), FileHashes(), Net::Soulseek, user);
            x.sources[0].extra.insert(QStringLiteral("path"), QStringLiteral("@@share\\") + title(t) + QStringLiteral(".mkv"));
            return x;
        }
        const int folder = pick(3);
        FileHashes h;
        h.btih = btihOf(t, folder);
        if (kind < 70) {   // a folder torrent with its file list (an index that lists files)
            const QList<BundleFile> fl = folderFiles(t, folder);
            qint64 total = 0;
            for (const BundleFile &f : fl) total += f.size;
            SearchHit x = FakePlugin::makeHit(title(t) + QStringLiteral(" [folder ") + QString::number(folder) + QLatin1Char(']'), total, h, Net::BitTorrent);
            x.isBundle = true;
            x.files = fl;
            x.sources[0].user = UserRef();
            x.sources[0].uri = QStringLiteral("magnet:?xt=urn:btih:") + QString::fromLatin1(h.btih.toHex());
            x.sources[0].seeds = pick(500);
            x.sources[0].peers = pick(200);
            return x;
        }
        if (kind < 85) {   // the same folder from an index without its list (Rats: a file count)
            const QList<BundleFile> fl = folderFiles(t, folder);
            qint64 total = 0;
            for (const BundleFile &f : fl) total += f.size;
            SearchHit x = FakePlugin::makeHit(title(t) + QStringLiteral(" [folder ") + QString::number(folder) + QLatin1Char(']'), total, h, Net::BitTorrent);
            x.isBundle = true;
            x.sources[0].user = UserRef();
            x.sources[0].uri = QStringLiteral("magnet:?xt=urn:btih:") + QString::fromLatin1(h.btih.toHex());
            x.sources[0].seeds = pick(500);
            if (pick(2)) x.sources[0].extra.insert(QStringLiteral("files"), int(fl.size()));
            if (pick(4) == 0) {   // its list arrives later (setBundleFiles)
                *setFilesFor = t;
                *btih = h.btih;
                *files = fl;
            }
            return x;
        }
        // a torrent of one file, named like the file (probably one file: rule 2 by name and size)
        h.btih = bytes(quint32(t + 9000 + pick(2)), 20);
        SearchHit x = FakePlugin::makeHit(title(t) + QStringLiteral(".mkv"), sizeOf(t), h, Net::BitTorrent);
        x.isBundle = pick(2);
        x.sources[0].user = UserRef();
        x.sources[0].uri = QStringLiteral("magnet:?xt=urn:btih:") + QString::fromLatin1(h.btih.toHex());
        x.sources[0].seeds = pick(300);
        return x;
    }
};

QStringList sorted(QStringList l)
{
    l.sort();
    l.removeDuplicates();
    return l;
}

} // namespace

class TstSearchScale : public QObject {
    Q_OBJECT
private slots:
    void sameAsBefore_data()
    {
        QTest::addColumn<quint32>("seed");
        QTest::addColumn<int>("cap");
        for (quint32 seed : {1u, 2u, 3u, 4u})
            QTest::addRow("seed %u", seed) << seed << (seed % 2 ? 100000 : 120);
    }
    void sameAsBefore()
    {
        QFETCH(quint32, seed);
        QFETCH(int, cap);
        SearchMerger now, before;
        before.setRelinkAlways(true);
        Stream st(seed);
        int relinks = 0, fileListAsks = 0, removed = 0, setLists = 0;
        for (int step = 0; step < 1000; ++step) {
            int forTitle = -1;
            QByteArray btih;
            QList<BundleFile> files;
            const SearchHit h = st.next(&forTitle, &btih, &files);
            const bool allowNew = now.size() < cap;
            QCOMPARE(before.size() < cap, allowNew);
            const SearchMerger::Result a = now.add(h, allowNew);
            const SearchMerger::Result b = before.add(h, allowNew);
            QCOMPARE(a.index, b.index);
            QCOMPARE(a.added, b.added);
            QCOMPARE(a.candidate, b.candidate);
            QCOMPARE(sorted(a.removedKeys), sorted(b.removedKeys));
            QCOMPARE(sorted(a.changedKeys), sorted(b.changedKeys));
            relinks += a.changedKeys.isEmpty() ? 0 : 1;
            if (a.index >= 0) {
                const QStringList la = now.bundlesWorthFileList(a.index), lb = before.bundlesWorthFileList(b.index);
                QCOMPARE(la, lb);
                fileListAsks += la.size();
            }
            if (forTitle >= 0 && st.pick(2)) {
                const SearchMerger::Update ua = now.setBundleFiles(btih, files);
                const SearchMerger::Update ub = before.setBundleFiles(btih, files);
                QCOMPARE(sorted(ua.removedKeys), sorted(ub.removedKeys));
                QCOMPARE(sorted(ua.changedKeys), sorted(ub.changedKeys));
                ++setLists;
            }
            if (step % 97 == 96 && now.size() > 3) {   // a row goes (a late file list contradicts the type)
                const QString key = now.hits().at(st.pick(now.size())).key;
                QCOMPARE(now.remove(key), before.remove(key));
                ++removed;
            }
            if (step % 50 == 0 || step == 999) {
                const QStringList da = describeAll(now), db = describeAll(before);
                QCOMPARE(da.size(), db.size());
                for (int i = 0; i < da.size(); ++i)
                    QCOMPARE(da.at(i), db.at(i));
            }
        }
        int inner = 0, derived = 0;
        for (const SearchHit &x : now.hits()) {
            inner += int(x.innerMatches.size());
            for (const SearchSource &s : x.sources)
                derived += s.extra.contains(QStringLiteral("innerOf")) ? 1 : 0;
        }
        qInfo("seed %u: %d rows, %d inner matches, %d derived sources, %d steps with other rows changed, %d file lists asked, "
              "%d lists set later, %d rows removed",
              seed, now.size(), inner, derived, relinks, fileListAsks, setLists, removed);
        // the stream exercised what it is about
        QVERIFY(inner > 0 && derived > 0 && fileListAsks > 0 && setLists > 0);
    }

    void workPerHit()
    {
        SearchMerger m;
        const qint64 before = SearchMerger::workDone();
        std::mt19937 rng(7);
        int hits = 0;
        for (int i = 0; i < 40000; ++i) {
            // 20,000 files, each found twice (another user, then another network by name and size)
            const int f = i < 20000 ? i : int(rng() % 20000u);
            FileHashes h;
            const bool gnut = i >= 20000 && (rng() % 2);
            if (gnut) h.sha1 = bytes(quint32(f + 1), 20);
            else h.ed2k = bytes(quint32(f + 1), 16);
            const QString name = QStringLiteral("Sample Show part %1.mkv").arg(f);
            SearchHit x = FakePlugin::makeHit(gnut ? QString(name).replace(QLatin1Char(' '), QLatin1Char('.')) : name, 350 * MB + f * 7919LL, h,
                                              gnut ? Net::Gnutella : Net::ED2K, QStringLiteral("peer%1").arg(i % 777));
            const SearchMerger::Result r = m.add(x, true);
            if (r.index >= 0) m.bundlesWorthFileList(r.index);
            ++hits;
        }
        // a few folders with lists among them: the links are made, the rest stays cheap
        for (int t = 0; t < 20; ++t) {
            FileHashes h;
            h.btih = bytes(quint32(70000 + t), 20);
            SearchHit x = FakePlugin::makeHit(QStringLiteral("Sample Show folder %1").arg(t), 400 * MB, h, Net::BitTorrent);
            x.isBundle = true;
            x.files = {BundleFile{QStringLiteral("Sample Show part %1.mkv").arg(t), 350 * MB + t * 7919LL, 0},
                       BundleFile{QStringLiteral("notes.txt"), 2000, 1}};
            m.add(x, true);
            ++hits;
        }
        for (int i = 0; i < 2000; ++i) {
            FileHashes h;
            h.ed2k = bytes(quint32(int(rng() % 20000u) + 1), 16);
            m.add(FakePlugin::makeHit(QStringLiteral("x.mkv"), 1, h, Net::Kad, QStringLiteral("late%1").arg(i)), true);
            ++hits;
        }
        const qint64 work = SearchMerger::workDone() - before;
        qInfo("%d rows, %d hits: %lld rows looked at, %.1f per hit", m.size(), hits, work, double(work) / hits);
        QCOMPARE(m.size(), 20020);
        // before search-1 every hit looked at every row (relinkAll): about 10,000 per hit here
        QVERIFY2(work < qint64(hits) * 50, qPrintable(QStringLiteral("%1 rows looked at for %2 hits").arg(work).arg(hits)));
    }
};

QTEST_GUILESS_MAIN(TstSearchScale)
#include "tst_search_scale.moc"

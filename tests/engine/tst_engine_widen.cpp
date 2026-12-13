// SPDX-License-Identifier: GPL-3.0-or-later
// [bundle-1] A file that belongs to a multi-file torrent (docs/briefs/bundle-1.md, part A): a request that asks for more
// of a torrent than the download of it wants widens that download (wanted = the union, one row for the torrent with
// the torrent's name and size, the finished file kept and not fetched again); a request that asks for nothing new is
// "here already". The real BitTorrent plugin on 127.0.0.1: node A seeds a generated folder torrent of three files,
// the engine (node B) downloads from it. Generated content, invented names.
//   insideThenWhole (listed / cleared / removed keeping the file / partial removed keeping its data)
//                         one file from Search through its "BT (inside ...)" source, finished; then the whole torrent
//   insideRunningThenWhole the same while the first download still runs
//   insideThenOtherInside one file, then another file of the same torrent from Search
//   selectedThenWhole     Select Files with one file, finished; then the whole torrent
//   wholeThenInside       the whole torrent, finished; then one file of it from Search: "here already"
//   selectedThenSame      Select Files with one file, finished; then the same file again: "here already"
#include <QtTest/QTest>

#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include "bt_node.h"
#include "engine_env.h"
#include "torrent_files.h"

using namespace mx;
using namespace mx::etest;

namespace {

const QString kTorrentName = QStringLiteral("Sample Show Season 1");
const QStringList kFiles = {QStringLiteral("Sample Show 1x01 Pilot.bin"), QStringLiteral("Sample Show 1x02 Second.bin"),
                            QStringLiteral("Sample Show 1x03 Third.bin")};
const QList<qint64> kSizes = {3 * 1000 * 1000 + 7, 2 * 1000 * 1000 + 3, 1500 * 1000 + 1};
constexpr int kPiece = 16384;

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

QByteArray makeTorrent(const QString &path)
{
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(path).toStdString()), kPiece, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(path).absolutePath()).toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    return QByteArray(out.data(), int(out.size()));
}

QString idOf(const QByteArray &torrent)
{
    lt::error_code ec;
    const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(torrent.constData(), torrent.size()), ec, lt::load_torrent_limits{});
    return ec || !atp.ti ? QString() : QString::fromLatin1(QByteArray(atp.ti->info_hashes().v1.data(), 20).toHex());
}

// every file under dir with its size: "<relative path> <size>"
QStringList filesUnder(const QString &dir)
{
    QStringList out;
    QDirIterator it(dir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        out << QStringLiteral("%1 %2").arg(QDir(dir).relativeFilePath(p), QString::number(QFileInfo(p).size()));
    }
    out.sort();
    return out;
}

struct Fixture {
    QList<QByteArray> data;
    QByteArray tor;
    QString tid;
    QByteArray btih;
    qint64 total = 0;
};

Fixture makeFixture(const QString &root)
{
    Fixture f;
    for (int i = 0; i < kFiles.size(); ++i) {
        f.data << randomBytes(kSizes.at(i), quint32(7100 + i));
        writeFile(root + QStringLiteral("/seed/") + kTorrentName + QLatin1Char('/') + kFiles.at(i), f.data.last());
        f.total += kSizes.at(i);
    }
    f.tor = makeTorrent(root + QStringLiteral("/seed/") + kTorrentName);
    f.tid = idOf(f.tor);
    f.btih = QByteArray::fromHex(f.tid.toLatin1());
    return f;
}

QString magnetOf(const Fixture &f) { return QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample%20Show%20Season%201").arg(f.tid); }

// the Search row of one file of the torrent, found on eD2k (its hashes) with the folder torrent as its derived source
// "BT (inside ...)" (SearchMerger::relinkAll)
SearchHit insideHit(const Fixture &f, int idx)
{
    SearchHit h;
    h.key = QStringLiteral("file-%1").arg(idx);
    h.fileName = kFiles.at(idx);
    h.size = kSizes.at(idx);
    h.hashes = hashesOf(f.data.at(idx), 3);
    SearchSource s;
    s.net = Net::BitTorrent;
    s.uri = magnetOf(f) + QStringLiteral("&so=%1").arg(idx);
    s.seeds = 1;
    FileHashes inner;
    inner.btih = f.btih;
    inner.btFileIndex = idx;
    s.extra.insert(QStringLiteral("candidate"), true);
    s.extra.insert(QStringLiteral("hashes"), inner.toVariant());
    s.extra.insert(QStringLiteral("innerOf"), QStringLiteral("bundle"));
    s.extra.insert(QStringLiteral("insideBundle"), kTorrentName);
    s.extra.insert(QStringLiteral("bundlePath"), kTorrentName + QLatin1Char('/') + kFiles.at(idx));
    s.extra.insert(QStringLiteral("btFileIndex"), idx);
    s.extra.insert(QStringLiteral("size"), kSizes.at(idx));
    s.extra.insert(QStringLiteral("fileName"), kFiles.at(idx));
    h.sources << s;
    return h;
}

// the Search row of the whole torrent (a folder: isBundle, its files known)
SearchHit bundleHit(const Fixture &f)
{
    SearchHit h;
    h.key = QStringLiteral("bundle");
    h.fileName = kTorrentName;
    h.size = f.total;
    h.isBundle = true;
    h.hashes.btih = f.btih;
    for (int i = 0; i < kFiles.size(); ++i) {
        BundleFile b;
        b.path = kTorrentName + QLatin1Char('/') + kFiles.at(i);
        b.size = kSizes.at(i);
        b.index = i;
        h.files << b;
    }
    SearchSource s;
    s.net = Net::BitTorrent;
    s.uri = magnetOf(f);
    s.seeds = 1;
    h.sources << s;
    return h;
}

// Select Files in Search (SearchTab::openBundleDialog)
DownloadRequest selectedRequest(const Fixture &f, const QList<int> &wanted)
{
    const SearchHit h = bundleHit(f);
    DownloadRequest r;
    r.name = h.fileName;
    r.size = h.size;
    r.hashes = h.hashes;
    r.sources = h.sources;
    r.wantedFiles = wanted;
    return r;
}

// the rows of the list that belong to this torrent (a download whose torrent it is or whose identity names it)
QList<TransferInfo> rowsOf(Env &env, const Fixture &f)
{
    QList<TransferInfo> out;
    for (const TransferInfo &t : env.engine->downloads())
        if (t.hashes.btih == f.btih || env.engine->debugInfo(t.id).value(QStringLiteral("torrentId")).toString() == f.tid) out << t;
    return out;
}

QString describe(Env &env, const Fixture &f)
{
    QStringList l;
    for (const TransferInfo &t : rowsOf(env, f)) {
        QStringList w;
        for (const BundleFile &b : t.files)
            if (b.wanted) w << QString::number(b.index);
        l << QStringLiteral("[%1 \"%2\" %3 bytes, done %4, state %5 \"%6\", files %7 wanted {%8}]")
                 .arg(t.id.left(8), t.name, QString::number(t.size), QString::number(t.done), QString::number(int(t.state)),
                      QString(t.statusText), QString::number(t.files.size()), w.join(QLatin1Char(',')));
    }
    return l.join(QLatin1Char(' '));
}

class Rig {
public:
    Rig(const QString &name, bool limit = false, bool library = false) : env(name, library), a(env.root + QStringLiteral("/nodeA")), b(env.root + QStringLiteral("/nodeB"), limit)
    {
        f = makeFixture(env.root);
        inc = env.root + QStringLiteral("/incoming");
    }
    bool up()
    {
        if (!a.start() || !b.start()) return false;
        QString err;
        a.be->addTorrent(QString(), f.tor, env.root + QStringLiteral("/seed"), false, {}, &err);
        if (!QTest::qWaitFor([&] { return a.be->snapshot(f.tid).finished; }, 60000)) return false;
        ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
        gn = env.addPlugin(Net::Gnutella, NetworkPlugin::CanFetchRanges);
        env.engineUp(b.be, b.plugin.get());
        return true;
    }
    // the torrent in B's session gets A as its peer (no DHT, no tracker)
    bool peer()
    {
        if (!QTest::qWaitFor([&] { return b.be->torrents().contains(f.tid); }, 30000)) return false;
        b.ctl->addPeer(f.tid, a.endpoint());
        return true;
    }
    qint64 uploadedByA() const { return a.be->snapshot(f.tid).uploadedBytes; }
    // what A reports it sent, once the number stays the same for 3 s (its report follows a moment later)
    qint64 settledUploadByA()
    {
        qint64 last = uploadedByA();
        QElapsedTimer same;
        same.start();
        QElapsedTimer all;
        all.start();
        while (same.elapsed() < 3000 && all.elapsed() < 20000) {
            QTest::qWait(200);
            const qint64 now = uploadedByA();
            if (now != last) {
                last = now;
                same.restart();
            }
        }
        return last;
    }
    QString fileOnDisk(int i) const { return inc + QLatin1Char('/') + kTorrentName + QLatin1Char('/') + kFiles.at(i); }
    bool whole(int i) const { return readFile(fileOnDisk(i)) == f.data.at(i); }
    // the first download: one file from Search through its "BT (inside ...)" source, until it is complete
    QString downloadInside(int idx)
    {
        const QString id = env.engine->downloadHit(insideHit(f, idx));
        if (id.isEmpty() || !peer()) return QString();
        if (!env.waitDone(id, 120000)) {
            qWarning("first download not done: %s", qPrintable(describe(env, f)));
            return QString();
        }
        return id;
    }
    ~Rig() { env.engineDown(true); }

    Env env;
    BtNode a, b;
    Fixture f;
    QString inc;
    TestPlugin *ed = nullptr;
    TestPlugin *gn = nullptr;
};

// after a widening request: one row for the torrent, the torrent's name and size, every wanted file whole, the
// files that were there already not fetched again, nothing on the disk for a file that is not wanted
void checkWidened(Rig &r, const QString &id, const QList<int> &wanted, const QList<int> &had, qint64 upBefore)
{
    Env &env = r.env;
    QVERIFY2(!id.isEmpty(), "the request was dropped");
    // it downloads again (not "Complete" at once)
    QVERIFY2(env.engine->transfer(id).state != TransferState::Completed || env.engine->transfer(id).done == env.engine->transfer(id).size,
             qPrintable(describe(env, r.f)));
    r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
    const bool done = QTest::qWaitFor([&] {
        bool all = env.engine->transfer(id).state == TransferState::Completed;
        for (int i : wanted) all = all && r.whole(i);
        return all;
    }, 120000);
    const qint64 up = r.settledUploadByA() - upBefore;
    const QList<TransferInfo> rows = rowsOf(env, r.f);
    qInfo("after: %s; disk: %s; A uploaded %lld bytes for it", qPrintable(describe(env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))), up);
    QVERIFY2(done, qPrintable(describe(env, r.f)));
    QCOMPARE(rows.size(), 1);
    const TransferInfo t = rows.first();
    QCOMPARE(t.id, id);
    qint64 wantedSize = 0, newSize = 0;
    for (int i : wanted) {
        wantedSize += kSizes.at(i);
        if (!had.contains(i)) newSize += kSizes.at(i);
    }
    if (wanted.size() == kFiles.size()) {
        QCOMPARE(t.name, kTorrentName);
        QCOMPARE(t.size, r.f.total);
    }
    QVERIFY2(t.isBundle, qPrintable(describe(env, r.f)));
    QCOMPARE(t.done, wantedSize);
    for (const BundleFile &b : t.files) QCOMPARE(b.wanted, wanted.contains(b.index));
    for (int i = 0; i < kFiles.size(); ++i) {
        if (wanted.contains(i)) QVERIFY2(r.whole(i), qPrintable(kFiles.at(i)));
        else QVERIFY2(!QFileInfo::exists(r.fileOnDisk(i)), qPrintable(QStringLiteral("not wanted, but on the disk: ") + kFiles.at(i)));
    }
    // the files it had are not fetched again: what A sent is the new files and at most a piece at each border
    QVERIFY2(up <= newSize + 4LL * kPiece, qPrintable(QStringLiteral("A uploaded %1 bytes, the new files are %2").arg(up).arg(newSize)));
}

} // namespace

class TstEngineWiden : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { registerMetaTypes(); }
    void insideThenWhole_data();
    void insideThenWhole();
    void insideRunningThenWhole();
    void insideThenOtherInside();
    void selectedThenWhole();
    void wholeThenInside();
    void selectedThenSame();
    void insideFinishedSharedAndSeeded();
    void selectAllInTransfers();
    void insideWithOtherNetworksThenWhole();
    void widenThenUntick();
    void wantedBeforeMetadata();
    void untickKeeps_data();
    void untickKeeps();
    void fileIntoPausedRow();
    void fileIntoRowWithoutPeers();
};

void TstEngineWiden::insideThenWhole_data()
{
    QTest::addColumn<QString>("first");
    QTest::newRow("listed") << QStringLiteral("listed");
    QTest::newRow("cleared") << QStringLiteral("cleared");
    QTest::newRow("removedKeep") << QStringLiteral("removedKeep");
    QTest::newRow("partialKept") << QStringLiteral("partialKept");
}

// one file finished (or, partialKept: half of it, removed keeping its data); then the whole torrent from Search
void TstEngineWiden::insideThenWhole()
{
    QFETCH(QString, first);
    const bool partial = first == QLatin1String("partialKept");
    Rig r(QStringLiteral("widen-") + first, partial);
    QVERIFY(r.up());
    QString id1;
    if (partial) {
        r.b.ctl->setRateLimits(400 * 1000, 0);
        id1 = r.env.engine->downloadHit(insideHit(r.f, 0));
        QVERIFY(r.peer());
        QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id1).done > kSizes.at(0) / 3; }, 60000), qPrintable(describe(r.env, r.f)));
        r.env.engine->removeDownload(id1, FileRemoval::Keep);
        QVERIFY(QTest::qWaitFor([&] { return r.env.engine->transfer(id1).id.isEmpty(); }, 10000));
        r.b.ctl->setRateLimits(0, 0);
    } else {
        id1 = r.downloadInside(0);
        QVERIFY(!id1.isEmpty());
        QVERIFY(r.whole(0));
        if (first == QLatin1String("cleared")) r.env.engine->clearCompleted();
        if (first == QLatin1String("removedKeep")) r.env.engine->removeDownload(id1, FileRemoval::Keep);
        if (first != QLatin1String("listed")) QVERIFY(QTest::qWaitFor([&] { return r.env.engine->transfer(id1).id.isEmpty(); }, 10000));
    }
    qInfo("before: %s; disk: %s; in the session: %d", qPrintable(describe(r.env, r.f)), qPrintable(r.inc.isEmpty() ? QString() : filesUnder(r.inc).join(QStringLiteral(", "))),
          int(r.b.be->torrents().contains(r.f.tid)));
    const qint64 upBefore = r.settledUploadByA();
    const QString id2 = r.env.engine->downloadHit(bundleHit(r.f));
    QTest::qWait(1500);
    qInfo("at once: id %s (first %s); %s; disk: %s", qPrintable(id2.left(8)), qPrintable(id1.left(8)), qPrintable(describe(r.env, r.f)),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    checkWidened(r, id2, {0, 1, 2}, partial ? QList<int>{} : QList<int>{0}, upBefore);
    if (first == QLatin1String("listed")) QCOMPARE(id2, id1);
}

// the whole torrent is asked for while the download of one of its files still runs
void TstEngineWiden::insideRunningThenWhole()
{
    Rig r(QStringLiteral("widen-running"), true);
    QVERIFY(r.up());
    r.b.ctl->setRateLimits(300 * 1000, 0);
    const QString id1 = r.env.engine->downloadHit(insideHit(r.f, 0));
    QVERIFY(r.peer());
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id1).done > kSizes.at(0) / 4; }, 60000), qPrintable(describe(r.env, r.f)));
    const qint64 doneAtRequest = r.env.engine->transfer(id1).done;
    QVERIFY(r.env.engine->transfer(id1).state != TransferState::Completed);
    const qint64 upBefore = r.uploadedByA();
    const QString id2 = r.env.engine->downloadHit(bundleHit(r.f));
    QTest::qWait(1000);
    qInfo("at once (file 0 had %lld of %lld bytes): id %s (first %s); %s", doneAtRequest, kSizes.at(0), qPrintable(id2.left(8)), qPrintable(id1.left(8)),
          qPrintable(describe(r.env, r.f)));
    QVERIFY(doneAtRequest < kSizes.at(0));
    QCOMPARE(id2, id1);
    QCOMPARE(rowsOf(r.env, r.f).size(), 1);
    QVERIFY(r.env.engine->transfer(id1).state != TransferState::Completed);
    r.b.ctl->setRateLimits(0, 0);
    checkWidened(r, id2, {0, 1, 2}, {}, upBefore);
    QVERIFY(r.settledUploadByA() <= r.f.total + 4LL * kPiece);   // nothing twice
}

// one file, then another file of the same torrent from Search: one row wants both, the third is never on the disk
void TstEngineWiden::insideThenOtherInside()
{
    Rig r(QStringLiteral("widen-other"));
    QVERIFY(r.up());
    const QString id1 = r.downloadInside(0);
    QVERIFY(!id1.isEmpty());
    const qint64 upBefore = r.settledUploadByA();
    const QString id2 = r.env.engine->downloadHit(insideHit(r.f, 1));
    QTest::qWait(1500);
    qInfo("at once: id %s (first %s); %s; disk: %s", qPrintable(id2.left(8)), qPrintable(id1.left(8)), qPrintable(describe(r.env, r.f)),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QCOMPARE(id2, id1);
    checkWidened(r, id2, {0, 1}, {0}, upBefore);
}

// Select Files with one file, finished; then the whole torrent
void TstEngineWiden::selectedThenWhole()
{
    Rig r(QStringLiteral("widen-selected"));
    QVERIFY(r.up());
    const QString id1 = r.env.engine->download(selectedRequest(r.f, {1}));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id1, 120000), qPrintable(describe(r.env, r.f)));
    QVERIFY(r.whole(1));
    const qint64 upBefore = r.settledUploadByA();
    const QString id2 = r.env.engine->downloadHit(bundleHit(r.f));
    QTest::qWait(1500);
    qInfo("at once: id %s (first %s); %s; disk: %s", qPrintable(id2.left(8)), qPrintable(id1.left(8)), qPrintable(describe(r.env, r.f)),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QCOMPARE(id2, id1);
    checkWidened(r, id2, {0, 1, 2}, {1}, upBefore);
}

// the whole torrent finished; one file of it from Search asks for nothing new: here already, no second row, nothing
// fetched, the row stays complete
void TstEngineWiden::wholeThenInside()
{
    Rig r(QStringLiteral("widen-reverse"));
    QVERIFY(r.up());
    const QString id1 = r.env.engine->downloadHit(bundleHit(r.f));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id1, 120000), qPrintable(describe(r.env, r.f)));
    const qint64 upBefore = r.settledUploadByA();
    QSignalSpy notices(r.env.engine.get(), &TransferService::downloadNotice);
    const QString id2 = r.env.engine->downloadHit(insideHit(r.f, 2));
    QTest::qWait(3000);
    qInfo("at once: id %s (first %s); %s; disk: %s; %d rows in the list", qPrintable(id2.left(8)), qPrintable(id1.left(8)), qPrintable(describe(r.env, r.f)),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))), int(r.env.engine->downloads().size()));
    QCOMPARE(id2, id1);
    QCOMPARE(r.env.engine->downloads().size(), 1);
    QCOMPARE(r.env.engine->transfer(id1).state, TransferState::Completed);
    QCOMPARE(r.settledUploadByA(), upBefore);
}

// Select Files with one file, finished; the same file again (Select Files): nothing new, here already
void TstEngineWiden::selectedThenSame()
{
    Rig r(QStringLiteral("widen-same"));
    QVERIFY(r.up());
    const QString id1 = r.env.engine->download(selectedRequest(r.f, {2}));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id1, 120000), qPrintable(describe(r.env, r.f)));
    const QString id2 = r.env.engine->download(selectedRequest(r.f, {2}));
    QTest::qWait(1500);
    QCOMPARE(id2, id1);
    QCOMPARE(r.env.engine->downloads().size(), 1);
    QCOMPARE(r.env.engine->transfer(id1).state, TransferState::Completed);
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(0)));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(1)));
}

// the owner's question: one file of a folder torrent downloaded through its "BT (inside ...)" source and finished. Is
// it shared on the other networks (the library, which eD2k, Kad, Gnutella and the OctoMX network offer from), and
// does it keep seeding inside its torrent (a third node that only knows B gets the file from B)?
void TstEngineWiden::insideFinishedSharedAndSeeded()
{
    Rig r(QStringLiteral("widen-share"), false, true);
    r.env.settings.setValue(QString(keys::transfers::ShareCompleted), true);   // the default
    QVERIFY(r.up());
    const QString id = r.downloadInside(0);
    QVERIFY(!id.isEmpty());
    SharedFile sf;
    const bool shared = QTest::qWaitFor([&] { return r.env.library->findByHash(hashesOf(r.f.data.at(0), 2), &sf); }, 30000);
    const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid);
    qInfo("shared: %s (%s); B's torrent: state %d, file 0 %lld of %lld, paused %d, wanted %d %d %d", shared ? "yes" : "no",
          qPrintable(sf.path), int(sn.state), sn.files.value(0).done, sn.files.value(0).size, int(sn.paused),
          sn.files.value(0).priority, sn.files.value(1).priority, sn.files.value(2).priority);
    // A goes away: only B has the file
    r.a.be->removeTorrent(r.f.tid, false);
    BtNode c(r.env.root + QStringLiteral("/nodeC"));
    QVERIFY(c.start());
    QString err;
    QVERIFY2(!c.be->addTorrent(QString(), r.f.tor, r.env.root + QStringLiteral("/c"), false, {0}, &err).isEmpty(), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return c.be->torrents().contains(r.f.tid); }, 30000));
    c.ctl->addPeer(r.f.tid, r.b.endpoint());
    const bool seeded = QTest::qWaitFor([&] { return c.be->snapshot(r.f.tid).finished; }, 120000);
    const bool got = readFile(r.env.root + QStringLiteral("/c/") + kTorrentName + QLatin1Char('/') + kFiles.at(0)) == r.f.data.at(0);
    qInfo("seeded inside its torrent: %s (C has file 0 whole: %s, B uploaded %lld bytes)", seeded ? "yes" : "no", got ? "yes" : "no",
          r.b.be->snapshot(r.f.tid).uploadedBytes);
    QVERIFY2(shared, "the finished file is not in the library");
    QCOMPARE(QFileInfo(sf.path).canonicalFilePath(), QFileInfo(r.fileOnDisk(0)).canonicalFilePath());
    QVERIFY2(seeded, "B does not seed the file inside its torrent");
    QVERIFY(got);
}

// Select Files in Transfers with every file ticked: the window gives an empty list ("all"); the backend must get every
// file, not none (an empty list there wants nothing)
void TstEngineWiden::selectAllInTransfers()
{
    Rig r(QStringLiteral("widen-all"));
    QVERIFY(r.up());
    const QString id = r.env.engine->download(selectedRequest(r.f, {1}));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    const qint64 upBefore = r.settledUploadByA();
    r.env.engine->setWantedFiles(id, {});
    QTest::qWait(3000);
    qInfo("at once: %s; disk: %s", qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    checkWidened(r, id, {0, 1, 2}, {1}, upBefore);
}

// the owner's real case: the first file came from a Search row with sources on several networks (BT inside the
// torrent, eD2k, Gnutella). After the widening those sources serve their own file only (never asked for a byte past its
// end), and the torrent's row names what it is: the torrent, its size, BitTorrent while it downloads the other files
// (the eD2k and Gnutella copies of a complete file have nothing more to give)
void TstEngineWiden::insideWithOtherNetworksThenWhole()
{
    Rig r(QStringLiteral("widen-nets"), true);
    QVERIFY(r.up());
    SourceConfig c;
    c.data = r.f.data.at(0);
    c.bytesPerSec = 256 * 1024;
    SearchHit h = insideHit(r.f, 0);
    const QString edUri = QStringLiteral("ed2k://|file|%1|%2|%3|/").arg(kFiles.at(0)).arg(kSizes.at(0)).arg(QString::fromLatin1(h.hashes.ed2k.toHex()));
    h.sources << r.ed->addSource(edUri, c, QStringLiteral("eMuleVisitor"))
              << r.gn->addSource(QStringLiteral("gnut://sample-f0"), c, QStringLiteral("198.51.100.8:6346"));
    const QString id1 = r.env.engine->downloadHit(h);
    QVERIFY(!id1.isEmpty());
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id1, 120000), qPrintable(describe(r.env, r.f)));
    const qint64 edBefore = r.ed->served(edUri), gnBefore = r.gn->served(QStringLiteral("gnut://sample-f0"));
    qInfo("first file: eD2k served %lld, Gnutella %lld bytes", edBefore, gnBefore);
    const qint64 upBefore = r.settledUploadByA();   // also: the eD2k and Gnutella sources have been idle for 3 s and more
    r.b.ctl->setRateLimits(300 * 1000, 0);   // the rest takes a while: the row is seen while it downloads
    const QString id2 = r.env.engine->downloadHit(bundleHit(r.f));
    QCOMPARE(id2, id1);
    QTest::qWait(2500);   // a source counts as active for 5 s after its last byte
    const TransferInfo during = r.env.engine->transfer(id1);
    r.b.ctl->setRateLimits(0, 0);
    QStringList nets;
    for (Net n : during.networks) nets << netName(n);
    QStringList srcs;
    for (const TransferSource &s : during.sources) srcs << netName(s.net);
    qInfo("while widening: networks %s; sources %s; %s", qPrintable(nets.join(QLatin1Char('+'))), qPrintable(srcs.join(QLatin1Char(','))),
          qPrintable(describe(r.env, r.f)));
    checkWidened(r, id1, {0, 1, 2}, {0}, upBefore);
    // the other networks' copies of file 0: never asked for a byte past its end, nothing more after it was complete
    for (TestPlugin *p : {r.ed, r.gn})
        for (const auto &st : p->stats)
            for (const auto &q : st->requests)
                QVERIFY2(q.first + q.second <= kSizes.at(0), qPrintable(QStringLiteral("%1 asked %2+%3").arg(st->uri).arg(q.first).arg(q.second)));
    QCOMPARE(r.ed->served(edUri), edBefore);
    QCOMPARE(r.gn->served(QStringLiteral("gnut://sample-f0")), gnBefore);
    QVERIFY2(during.isBundle && during.name == kTorrentName && during.size == kSizes.at(0) + kSizes.at(1) + kSizes.at(2), qPrintable(describe(r.env, r.f)));
    QVERIFY2(during.state != TransferState::Completed, qPrintable(describe(r.env, r.f)));
    QVERIFY2(during.networks == QList<Net>({Net::BitTorrent}), qPrintable(nets.join(QLatin1Char('+'))));
}

// a widening wants files that hold nothing yet (libtorrent makes them: Linux a hollow file of full size, Windows an
// empty one); unticked again in Select Files before any of their data came, they must not stay on the disk
void TstEngineWiden::widenThenUntick()
{
    Rig r(QStringLiteral("widen-untick"));
    QVERIFY(r.up());
    const QString id = r.env.engine->download(selectedRequest(r.f, {1}));
    QVERIFY(r.peer());
    QVERIFY2(QTest::qWaitFor([&] { return r.b.be->snapshot(r.f.tid).hasMetadata; }, 60000), qPrintable(describe(r.env, r.f)));
    r.env.engine->pause(id);
    QTest::qWait(500);
    r.env.engine->setWantedFiles(id, {1, 2});
    QTest::qWait(2000);
    const bool made = QFileInfo::exists(r.fileOnDisk(2));
    qInfo("widened while paused: file 2 on the disk: %s (%lld bytes); %s; disk: %s", made ? "yes" : "no", QFileInfo(r.fileOnDisk(2)).size(),
          qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    r.env.engine->setWantedFiles(id, {1});
    QTest::qWait(2000);
    qInfo("unticked: %s; disk: %s", qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QVERIFY2(!QFileInfo::exists(r.fileOnDisk(2)), "an unwanted file that holds nothing stayed on the disk");
    r.env.engine->resume(id);
    r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id).state == TransferState::Completed && r.whole(1); }, 120000),
             qPrintable(describe(r.env, r.f)));
    QTest::qWait(1000);
    qInfo("after: %s; disk: %s", qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(0)));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(2)));
    QCOMPARE(rowsOf(r.env, r.f).size(), 1);
}

// a torrent added for all its files whose wish changes before its metadata came (the files chosen, or "nothing yet"
// as a fallback to a part file does): when its names are decided it gets that wish at once; before, every file was
// wanted for a moment, so libtorrent made all of them (Linux: hollow, full size; Windows: empty) and they stayed
void TstEngineWiden::wantedBeforeMetadata()
{
    Rig r(QStringLiteral("widen-early"));
    QVERIFY(r.up());
    DownloadRequest whole = selectedRequest(r.f, {});
    const QString id = r.env.engine->download(whole);
    QVERIFY(!id.isEmpty());
    QVERIFY(QTest::qWaitFor([&] { return r.b.be->torrents().contains(r.f.tid); }, 30000));
    QVERIFY(!r.b.be->snapshot(r.f.tid).hasMetadata);
    r.env.engine->setWantedFiles(id, {1});
    QTest::qWait(300);
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    QTest::qWait(1000);
    qInfo("after: %s; disk: %s", qPrintable(describe(r.env, r.f)), qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QVERIFY(r.whole(1));
    QVERIFY2(!QFileInfo::exists(r.fileOnDisk(0)), "file 0, never wanted, is on the disk");
    QVERIFY2(!QFileInfo::exists(r.fileOnDisk(2)), "file 2, never wanted, is on the disk");
}

void TstEngineWiden::untickKeeps_data()
{
    QTest::addColumn<QString>("kind");
    QTest::newRow("madeFolder") << QStringLiteral("madeFolder");   // made by the widening, empty: it goes, and its folder
    QTest::newRow("partialByte") << QStringLiteral("partialByte");   // made by the widening, one byte of a piece: it stays
    QTest::newRow("userEmptyFile") << QStringLiteral("userEmptyFile");   // the user's empty file, there before: it stays
    QTest::newRow("seededInPlace") << QStringLiteral("seededInPlace");   // seeded in place, the user's empty file unticked
}

// [bundle-1] the removal of an unticked file that holds nothing (Worker::applyWanted), on the backend alone (no peer, so
// no data comes): only a file this session made wanted and that was not on the disk then, only while it holds no byte
// (a block written into a piece that is not complete yet counts: libtorrent's progress says 0 for it), and the folders
// made for it when they are empty
void TstEngineWiden::untickKeeps()
{
    QFETCH(QString, kind);
    Env env(QStringLiteral("widen-keep-") + kind, false);
    const Fixture f = makeFixture(env.root);
    BtNode c(env.root + QStringLiteral("/nodeC"));
    QVERIFY(c.start());
    const QString save = env.root + QStringLiteral("/c");
    const QString dir = save + QLatin1Char('/') + kTorrentName;
    const QString file2 = dir + QLatin1Char('/') + kFiles.at(2);
    const bool user = kind == QLatin1String("userEmptyFile") || kind == QLatin1String("seededInPlace");
    if (kind == QLatin1String("seededInPlace"))   // "Open Torrent File To" onto the user's folder: files 0 and 1 whole
        for (int i = 0; i < 2; ++i) writeFile(dir + QLatin1Char('/') + kFiles.at(i), f.data.at(i));
    if (user) {
        writeFile(file2, QByteArray());
        QVERIFY(QFileInfo(file2).isFile() && QFileInfo(file2).size() == 0);
    }
    QString err;
    const QList<int> first = kind == QLatin1String("seededInPlace") ? QList<int>{} : QList<int>{1};
    QVERIFY2(!c.be->addTorrent(QString(), f.tor, save, false, first, &err).isEmpty(), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return c.be->torrents().contains(f.tid) && c.be->snapshot(f.tid).hasMetadata; }, 30000));
    if (kind == QLatin1String("seededInPlace"))
        QVERIFY2(QTest::qWaitFor([&] {   // checked: file 0 whole, file 1 but its piece shared with the empty file 2
            const TorrentSnapshot s = c.be->snapshot(f.tid);
            return s.files.value(0).done == kSizes.at(0) && s.files.value(1).done >= kSizes.at(1) - kPiece;
        }, 30000), qPrintable(QStringLiteral("file 0 %1, file 1 %2").arg(c.be->snapshot(f.tid).files.value(0).done).arg(c.be->snapshot(f.tid).files.value(1).done)));
    QTest::qWait(1000);
    const bool dirBefore = QFileInfo::exists(dir);
    if (kind != QLatin1String("seededInPlace")) {
        c.be->setWantedFiles(f.tid, {1, 2});   // the widening (or Select Files ticking file 2)
        QVERIFY2(QTest::qWaitFor([&] { return QFileInfo::exists(file2); }, 10000), "libtorrent did not make the newly wanted file");
    }
    QTest::qWait(1000);
    if (kind == QLatin1String("partialByte")) {   // one byte of a block in file 2's first piece, the piece not complete
        QFile w(file2);
        QVERIFY(w.open(QIODevice::ReadWrite));
        QVERIFY(w.seek(100));
        QVERIFY(w.write(f.data.at(2).mid(100, 1)) == 1);
        w.close();
    }
    const qint64 sizeBefore = QFileInfo(file2).size();
    qInfo("%s: folder there before the widening: %s; file 2 before the untick: %lld bytes; done %lld", qPrintable(kind), dirBefore ? "yes" : "no", sizeBefore,
          c.be->snapshot(f.tid).files.value(2).done);
    QCOMPARE(c.be->snapshot(f.tid).files.value(2).done, 0LL);
    c.be->setWantedFiles(f.tid, kind == QLatin1String("seededInPlace") ? QList<int>{0, 1} : QList<int>{1});
    QTest::qWait(2000);
    qInfo("%s: after the untick: file 2 %s (%lld bytes), folder %s; disk: %s", qPrintable(kind), QFileInfo::exists(file2) ? "there" : "gone",
          QFileInfo(file2).size(), QFileInfo::exists(dir) ? "there" : "gone", qPrintable(filesUnder(save).join(QStringLiteral(", "))));
    if (kind == QLatin1String("madeFolder")) {
        QVERIFY2(!QFileInfo::exists(file2), "an unwanted file made by the widening that holds nothing stayed");
        QVERIFY2(!dirBefore, "the folder was there before: the case does not test the folder");
        QVERIFY2(!QFileInfo::exists(dir), "the empty folder made for it stayed");
    } else if (kind == QLatin1String("partialByte")) {
        QVERIFY2(QFileInfo::exists(file2), "a file holding a byte was removed");
        QFile rd(file2);
        QVERIFY(rd.open(QIODevice::ReadOnly) && rd.seek(100));
        QCOMPARE(rd.read(1), f.data.at(2).mid(100, 1));
    } else {
        QVERIFY2(QFileInfo(file2).isFile(), "the user's file was removed");
        for (int i = 0; i < 2 && user && kind == QLatin1String("seededInPlace"); ++i)
            QCOMPARE(readFile(dir + QLatin1Char('/') + kFiles.at(i)), f.data.at(i));
    }
    c.be->removeTorrent(f.tid, false);
}

namespace {
// file idx of the torrent from Search as the owner sees it: found on eD2k and Gnutella (sources that have that file),
// with the folder torrent as its "BT (inside ...)" source. A plain file request: no btih of its own
SearchHit fileWithOtherNetworks(Rig &r, int idx, int bytesPerSec, QString *edUri)
{
    SourceConfig c;
    c.data = r.f.data.at(idx);
    c.bytesPerSec = bytesPerSec;
    SearchHit h = insideHit(r.f, idx);
    *edUri = QStringLiteral("ed2k://|file|%1|%2|%3|/").arg(kFiles.at(idx)).arg(kSizes.at(idx)).arg(QString::fromLatin1(h.hashes.ed2k.toHex()));
    h.sources << r.ed->addSource(*edUri, c, QStringLiteral("eMuleVisitor"))
              << r.gn->addSource(QStringLiteral("gnut://sample-f%1").arg(idx), c, QStringLiteral("198.51.100.8:6346"));
    return h;
}
} // namespace

// [bundle-1] a file of the torrent asked for in Search (a plain request with a "BT (inside ...)" source) while the
// torrent's download is paused by the user: the file joins that row, the row stays paused (nothing is fetched, from
// no network) and the notice says so; resumed, it downloads the file
void TstEngineWiden::fileIntoPausedRow()
{
    Rig r(QStringLiteral("widen-paused"), true);
    QVERIFY(r.up());
    r.b.ctl->setRateLimits(300 * 1000, 0);
    const QString id = r.env.engine->download(selectedRequest(r.f, {0}));
    QVERIFY(r.peer());
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id).done > kSizes.at(0) / 4; }, 60000), qPrintable(describe(r.env, r.f)));
    r.env.engine->pause(id);
    QVERIFY(QTest::qWaitFor([&] { return r.env.engine->transfer(id).state == TransferState::Paused; }, 10000));
    r.b.ctl->setRateLimits(0, 0);
    const qint64 upBefore = r.settledUploadByA();
    QTest::qWait(1000);   // the pieces that came before the pause are checked and counted by now
    const qint64 doneBefore = r.env.engine->transfer(id).done;
    QSignalSpy notices(r.env.engine.get(), &TransferService::downloadNotice);
    QString edUri;
    const QString id2 = r.env.engine->downloadHit(fileWithOtherNetworks(r, 1, 1000 * 1000, &edUri));
    QTest::qWait(4000);
    QStringList said;
    for (const QList<QVariant> &n : notices) said << n.value(1).toString();
    const TransferInfo t = r.env.engine->transfer(id);
    qInfo("paused row asked for file 1: id %s; %s; notices: %s; eD2k served %lld, Gnutella %lld, A %lld bytes", qPrintable(id2.left(8)),
          qPrintable(describe(r.env, r.f)), qPrintable(said.join(QStringLiteral(" | "))), r.ed->served(edUri),
          r.gn->served(QStringLiteral("gnut://sample-f1")), r.uploadedByA() - upBefore);
    QCOMPARE(id2, id);
    QCOMPARE(rowsOf(r.env, r.f).size(), 1);
    QCOMPARE(t.state, TransferState::Paused);
    QCOMPARE(t.done, doneBefore);
    bool wants1 = false;
    for (const BundleFile &b : t.files) wants1 = wants1 || (b.index == 1 && b.wanted);
    QVERIFY2(wants1, qPrintable(describe(r.env, r.f)));
    QCOMPARE(r.ed->served(edUri), 0LL);
    QCOMPARE(r.gn->served(QStringLiteral("gnut://sample-f1")), 0LL);
    QCOMPARE(r.uploadedByA(), upBefore);
    QCOMPARE(said.size(), 1);
    QCOMPARE(said.first(), QStringLiteral("\"%1\" is now part of the download of \"%2\", which is paused: resume it to download.").arg(kFiles.at(1), kTorrentName));
    r.env.engine->resume(id);
    r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return r.env.engine->transfer(id).state == TransferState::Completed && r.whole(0) && r.whole(1); }, 120000),
             qPrintable(describe(r.env, r.f)));
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(2)));
}

// [bundle-1] the same while the torrent has no peer at all (its only seed went away after file 0): file 1 comes from
// the eD2k and Gnutella sources through the torrent's row, into the torrent's file, every piece checked by the
// torrent's piece hashes. KNOWN LIMIT (6.01): the last piece of file 1 also holds the start of file 2, which is not
// wanted and which no source of another network has; such a piece is fetched only from BitTorrent peers
// (TorrentStore: a piece is "coverable" only when every file in it has a source), so the last bytes of file 1 stay
// missing and the row waits for a peer, though the eD2k source has those bytes and the file's eD2k hash could check
// them. The test pins what happens now; the expected failure turns into a pass the day the engine finishes such a file
void TstEngineWiden::fileIntoRowWithoutPeers()
{
    Rig r(QStringLiteral("widen-nopeers"));
    QVERIFY(r.up());
    const QString id = r.env.engine->download(selectedRequest(r.f, {0}));
    QVERIFY(r.peer());
    QVERIFY2(r.env.waitDone(id, 120000), qPrintable(describe(r.env, r.f)));
    r.a.be->removeTorrent(r.f.tid, false);   // the only seed goes away
    QVERIFY(QTest::qWaitFor([&] { const TorrentSnapshot s = r.b.be->snapshot(r.f.tid); return s.peers + s.seeds == 0; }, 30000));
    QString edUri;
    const QString id2 = r.env.engine->downloadHit(fileWithOtherNetworks(r, 1, 0, &edUri));
    QCOMPARE(id2, id);
    const qint64 end1 = kSizes.at(0) + kSizes.at(1);
    const qint64 tail = end1 % kPiece;   // the bytes of file 1 in the piece it shares with file 2
    QVERIFY(tail > 0);
    // everything of file 1 but that piece arrives from the other networks and is checked by the torrent's pieces
    QVERIFY2(QTest::qWaitFor([&] { return r.b.be->snapshot(r.f.tid).files.value(1).done >= kSizes.at(1) - tail; }, 120000), qPrintable(describe(r.env, r.f)));
    QTest::qWait(5000);   // and nothing more comes
    const TorrentSnapshot sn = r.b.be->snapshot(r.f.tid);
    const TransferInfo t = r.env.engine->transfer(id);
    const QByteArray disk = readFile(r.fileOnDisk(1));
    qInfo("no peers, file 1 from the other networks: %s; eD2k served %lld, Gnutella %lld bytes; the torrent: file 1 %lld of %lld, peers %d; "
          "file 1 on the disk: %lld bytes, the same as the source up to %lld; disk: %s",
          qPrintable(describe(r.env, r.f)), r.ed->served(edUri), r.gn->served(QStringLiteral("gnut://sample-f1")), sn.files.value(1).done,
          sn.files.value(1).size, sn.peers + sn.seeds, qint64(disk.size()), qint64(kSizes.at(1) - tail),
          qPrintable(filesUnder(r.inc).join(QStringLiteral(", "))));
    QCOMPARE(disk.left(int(kSizes.at(1) - tail)), r.f.data.at(1).left(int(kSizes.at(1) - tail)));
    QVERIFY(r.whole(0));
    QCOMPARE(rowsOf(r.env, r.f).size(), 1);
    QVERIFY(!QFileInfo::exists(r.fileOnDisk(2)));
    QCOMPARE(t.done, kSizes.at(0) + kSizes.at(1) - tail);
    QVERIFY2(t.state != TransferState::Completed, qPrintable(describe(r.env, r.f)));
    QEXPECT_FAIL("", "6.01 limit: a piece shared with an unwanted file that only BitTorrent has is not fetched from other networks", Continue);
    QVERIFY2(r.whole(1), qPrintable(QStringLiteral("the last %1 bytes of file 1 are missing; the row says \"%2\"").arg(tail).arg(QString(t.statusText))));
}

QTEST_MAIN(TstEngineWiden)
#include "tst_engine_widen.moc"

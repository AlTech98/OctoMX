// SPDX-License-Identifier: GPL-3.0-or-later
// [win-604] A torrent of folders on Windows: libtorrent names its files with '\' there, the program keeps and shows
// them with '/' (dafa418). The real BitTorrent plugin on 127.0.0.1: node A seeds a generated torrent with pad files
// (v1, canonical_files) of three files in two folders, a real core (RealCore) with the BitTorrent plugin downloads
// from it. Generated content; the names are words of OctoMX's own log messages, so that only the known names of the
// problem report can take them out of a log line. Runs on every system; on Linux and macOS the paths have '/' anyway.
//   folders  one file of the torrent (TransferInfo::torrentFiles; the engine's store tells its pad files by libtorrent's
//            own paths), then the whole torrent (TransferInfo::files) and the
//            torrent's list as the search knows it (with its pad files): '/' everywhere; Select Files shows the two
//            folders and no pad file; the problem report names no file in either spelling; a record written with '\'
//            (as 6.02 wrote them on Windows) is read with '/'
#include <QtTest/QTest>

#include <QtCore/QDirIterator>
#include <QtCore/QThreadPool>
#include <QtSql/QSqlDatabase>
#include <QtSql/QSqlError>
#include <QtSql/QSqlQuery>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTreeWidget>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>
#include <libtorrent/load_torrent.hpp>
#include <libtorrent/torrent_info.hpp>

#include "bt_node.h"
#include "engine_env.h"
#include "engine_fakes.h"
#include "torrent_files.h"
#include "core/engine/torrent_store.h"
#include "mx/problem_report.h"
#include "mx/services.h"
#include "ui/dialogs/simple_dialogs.h"

using namespace mx;
using namespace mx::etest;

namespace {

const QString kTop = QStringLiteral("Ready Queue");
// in the order of the torrent (torrentFiles sorts by path)
const QStringList kFiles = {QStringLiteral("Paused Sources/found every part.bin"), QStringLiteral("Shared Pieces/chosen data list.bin"),
                            QStringLiteral("small sample.bin")};
const QList<qint64> kSizes = {300 * 1000 + 7, 200 * 1000 + 3, 100 * 1000 + 1};
constexpr int kPiece = 16384;

void writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly)) f.write(data);
}

struct Fixture {
    QList<QByteArray> data;
    QByteArray tor;
    QString tid;
    QByteArray btih;
    QList<BundleFile> files;   // every file of the torrent, pad files too, '/' paths, the torrent's indexes
    qint64 total = 0;
};

Fixture makeFixture(const QString &root)
{
    Fixture f;
    for (int i = 0; i < kFiles.size(); ++i) {
        f.data << randomBytes(kSizes.at(i), quint32(6040 + i));
        writeFile(root + QStringLiteral("/seed/") + kTop + QLatin1Char('/') + kFiles.at(i), f.data.last());
        f.total += kSizes.at(i);
    }
    const QString path = root + QStringLiteral("/seed/") + kTop;
    // v1 with pad files between the files (canonical_files); the program names a hybrid torrent by its v2 hash
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(path).toStdString()), kPiece,
                          lt::create_torrent::v1_only | lt::create_torrent::canonical_files);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(path).absolutePath()).toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    f.tor = QByteArray(out.data(), int(out.size()));
    lt::error_code ec;
    const lt::add_torrent_params atp = lt::load_torrent_buffer(lt::span<char const>(f.tor.constData(), f.tor.size()), ec, lt::load_torrent_limits{});
    if (ec || !atp.ti) return f;
    f.btih = QByteArray(atp.ti->info_hashes().v1.data(), 20);
    f.tid = QString::fromLatin1(f.btih.toHex());
    const lt::file_storage &fs = atp.ti->layout();
    for (const lt::file_index_t i : fs.file_range()) {
        BundleFile b;
        b.path = QDir::fromNativeSeparators(QString::fromStdString(fs.file_path(i)));
        b.size = fs.file_size(i);
        b.index = int(static_cast<int>(i));
        f.files << b;
    }
    return f;
}

bool isPadPath(const QString &p) { return p.startsWith(QLatin1String(".pad/")) || p.contains(QLatin1String("/.pad/")); }

int indexOf(const Fixture &f, int k)
{
    for (const BundleFile &b : f.files)
        if (b.path == kTop + QLatin1Char('/') + kFiles.at(k)) return b.index;
    return -1;
}

QString magnetOf(const Fixture &f) { return QStringLiteral("magnet:?xt=urn:btih:%1&dn=Ready%20Queue").arg(f.tid); }

// one file of the torrent from Search, found on eD2k, with the torrent as its source "BT (inside ...)"
SearchHit insideHit(const Fixture &f, int k)
{
    const int idx = indexOf(f, k);
    SearchHit h;
    h.key = QStringLiteral("file-%1").arg(k);
    h.fileName = QFileInfo(kFiles.at(k)).fileName();
    h.size = kSizes.at(k);
    h.hashes = hashesOf(f.data.at(k), 3);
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
    s.extra.insert(QStringLiteral("insideBundle"), kTop);
    s.extra.insert(QStringLiteral("bundlePath"), kTop + QLatin1Char('/') + kFiles.at(k));
    s.extra.insert(QStringLiteral("btFileIndex"), idx);
    s.extra.insert(QStringLiteral("size"), kSizes.at(k));
    s.extra.insert(QStringLiteral("fileName"), h.fileName);
    h.sources << s;
    return h;
}

// the whole torrent from Search (a folder: its files known)
SearchHit bundleHit(const Fixture &f)
{
    SearchHit h;
    h.key = QStringLiteral("bundle");
    h.fileName = kTop;
    h.size = f.total;
    h.isBundle = true;
    h.hashes.btih = f.btih;
    for (const BundleFile &b : f.files)
        if (!isPadPath(b.path)) h.files << b;
    SearchSource s;
    s.net = Net::BitTorrent;
    s.uri = magnetOf(f);
    s.seeds = 1;
    h.sources << s;
    return h;
}

QString describe(const TransferInfo &t)
{
    QStringList files;
    for (const BundleFile &b : t.files) files << b.path;
    QStringList tf;
    for (const BundleFile &b : t.torrentFiles) tf << b.path;
    return QStringLiteral("[%1 \"%2\" state %3 done %4 of %5 files {%6} torrentFiles {%7} status \"%8\"]")
        .arg(t.id.left(8), t.name, QString::number(int(t.state)), QString::number(t.done), QString::number(t.size),
             files.join(QStringLiteral(", ")), tf.join(QStringLiteral(", ")), t.statusText);
}

bool finished(const TransferInfo &t)
{
    return !t.id.isEmpty() && (t.state == TransferState::Completed || t.state == TransferState::Seeding) && t.done >= t.size;
}

// the paths of a list: none with '\', each of the torrent's files once; pad files: none, some, or either
enum class Pads { None, Some, Either };
QString checkPaths(const QList<BundleFile> &l, Pads pads)
{
    QStringList real;
    int padCount = 0;
    for (const BundleFile &b : l) {
        if (b.path.contains(QLatin1Char('\\'))) return QStringLiteral("a path with '\\': ") + b.path;
        if (isPadPath(b.path)) {
            ++padCount;
            continue;
        }
        real << b.path;
    }
    real.sort();
    QStringList want;
    for (const QString &p : kFiles) want << kTop + QLatin1Char('/') + p;
    want.sort();
    if (real != want) return QStringLiteral("files {%1}, expected {%2}").arg(real.join(QStringLiteral(", ")), want.join(QStringLiteral(", ")));
    if (pads == Pads::Some && padCount == 0) return QStringLiteral("no pad file in the list (the case needs them)");
    if (pads == Pads::None && padCount > 0) return QStringLiteral("%1 pad files in the list").arg(padCount);
    return QString();
}

// what Select Files shows for a list: the folders as rows (the torrent's own folder not), no pad file
QString checkDialog(const QString &name, const QList<BundleFile> &files)
{
    ui::BundleFilesDialog dlg(name, files, {});
    auto *tree = dlg.findChild<QTreeWidget *>();
    if (!tree) return QStringLiteral("no tree in Select Files");
    QStringList top, leaves, all;
    std::function<void(QTreeWidgetItem *, const QString &)> walk = [&](QTreeWidgetItem *it, const QString &at) {
        const QString p = at.isEmpty() ? it->text(0) : at + QLatin1Char('/') + it->text(0);
        all << p;
        if (it->childCount() == 0) leaves << p;
        for (int i = 0; i < it->childCount(); ++i) walk(it->child(i), p);
    };
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        top << tree->topLevelItem(i)->text(0);
        walk(tree->topLevelItem(i), QString());
    }
    top.sort();
    leaves.sort();
    qInfo("Select Files for %lld files: %s", qlonglong(files.size()), qPrintable(all.join(QStringLiteral(" | "))));
    const QStringList wantTop = {QStringLiteral("Paused Sources"), QStringLiteral("Shared Pieces"), QStringLiteral("small sample.bin")};
    if (top != wantTop) return QStringLiteral("rows at the top {%1}, expected {%2}").arg(top.join(QStringLiteral(", ")), wantTop.join(QStringLiteral(", ")));
    QStringList wantLeaves = kFiles;
    wantLeaves.sort();
    if (leaves != wantLeaves) return QStringLiteral("files {%1}, expected {%2}").arg(leaves.join(QStringLiteral(", ")), wantLeaves.join(QStringLiteral(", ")));
    for (const QString &p : std::as_const(all))
        if (p.contains(QLatin1String(".pad")) || p.contains(QLatin1Char('\\'))) return QStringLiteral("a row ") + p;
    return QString();
}

} // namespace

class TstEngineWinPaths : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { registerMetaTypes(); }
    void folders();
};

void TstEngineWinPaths::folders()
{
    const QString root = testRoot() + QStringLiteral("/winpaths");
    QDir(root).removeRecursively();
    QDir().mkpath(root);
    const Fixture f = makeFixture(root);
    QVERIFY2(!f.tid.isEmpty(), "the torrent was not made");
    BtNode a(root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QString err;
    const QString added = a.be->addTorrent(QString(), f.tor, root + QStringLiteral("/seed"), false, {}, &err);
    QVERIFY2(added == f.tid, qPrintable(QStringLiteral("A added \"%1\" (%2), expected %3").arg(added, err, f.tid)));
    QVERIFY2(QTest::qWaitFor([&] { return a.be->snapshot(f.tid).finished; }, 60000), qPrintable([&] {
                 const TorrentSnapshot sn = a.be->snapshot(f.tid);
                 return QStringLiteral("A does not seed: %1, metadata %2, done %3 of %4, status \"%5\", error \"%6\"")
                     .arg(err, QString::number(int(sn.hasMetadata)), QString::number(sn.totalDone), QString::number(sn.totalSize), sn.statusText, sn.errorText);
             }()));

    // the downloading side: a real core with the BitTorrent plugin, on 127.0.0.1 only (as BtNode)
    const QString profile = root + QStringLiteral("/profileB");
    const QString inc = root + QStringLiteral("/incoming");
    auto makeCore = [&](bool withBt, NetworkPlugin **bt) {
        QList<NetworkPlugin *> plugins;
        if (withBt) plugins << createBitTorrentPlugin();
        if (bt) *bt = withBt ? plugins.first() : nullptr;
        Core *core = createRealCore(profile, plugins);
        Settings *s = core->settings();
        namespace k = keys;
        s->setValue(QString(k::transfers::IncomingDir), inc);
        s->setValue(QString(k::bt::Dht), false);
        s->setValue(QString(k::bt::Lsd), false);
        s->setValue(QString(k::connection::Upnp), false);
        s->setValue(QString(k::connection::NatPmp), false);
        s->setValue(QString(k::connection::Ipv6), false);
        s->setValue(QString(k::connection::BindInterface), QStringLiteral("127.0.0.1"));
        s->setValue(QString(k::bt::ListenPort), 0);
        s->setValue(QString(k::bt::ExtraTrackers), QStringList());
        s->setValue(QString(k::bt::SeedRatioLimit), 0.0);
        s->setValue(QStringLiteral("bt/allowMultipleConnectionsPerIp"), true);
        core->start();
        return core;
    };
    NetworkPlugin *btB = nullptr;
    Core *core = makeCore(true, &btB);
    auto *beB = dynamic_cast<TorrentBackend *>(btB);
    auto *ctlB = dynamic_cast<BitTorrentControl *>(btB);
    QVERIFY(beB && ctlB);
    QVERIFY2(QTest::qWaitFor([&] { return btB->status().listenPort > 0; }, 60000), "B's session did not listen");
    TransferService *tr = core->transfers();
    auto waitDone = [&](const QString &id) {
        const bool ok = QTest::qWaitFor([&] { return finished(tr->transfer(id)); }, 120000);
        if (!ok) qWarning("not done: %s", qPrintable(describe(tr->transfer(id))));
        return ok;
    };

    // 1. one file of it (Search, "BT (inside ...)"): the row lists the torrent's files
    const QString one = tr->downloadHit(insideHit(f, 0));
    QVERIFY(!one.isEmpty());
    QVERIFY(QTest::qWaitFor([&] { return beB->torrents().contains(f.tid); }, 30000));
    ctlB->addPeer(f.tid, a.endpoint());
    QVERIFY(waitDone(one));
    TransferInfo t = tr->transfer(one);
    qInfo("one file: %s", qPrintable(describe(t)));
    QVERIFY2(!t.torrentFiles.isEmpty(), qPrintable(describe(t)));
    QString why = checkPaths(t.torrentFiles, Pads::Either);   // pad files may be in it: the UI leaves them out by their path
    QVERIFY2(why.isEmpty(), qPrintable(QStringLiteral("torrentFiles: ") + why));
    why = checkDialog(t.torrentName.isEmpty() ? kTop : t.torrentName, t.torrentFiles);
    QVERIFY2(why.isEmpty(), qPrintable(QStringLiteral("Select Files of torrentFiles: ") + why));

    // 1b. the engine's store of the torrent tells the pad files by libtorrent's own paths ('\\' on Windows): it fills
    // them with zeros, so the last piece of a file before a pad can be completed from other networks
    {
        const engine::Tuning tuning = fastTuning();
        engine::TorrentStore store(beB, f.tid, QThreadPool::globalInstance(), &tuning);
        QVERIFY(store.hasMetadata());
        QStringList native;
        int pads = 0;
        for (int i = 0; i < store.snap().files.size(); ++i) {
            const QString path = store.snap().files.at(i).path;
            const bool pad = isPadPath(QDir::fromNativeSeparators(path));
            native << path;
            QVERIFY2(store.isPadFile(i) == pad, qPrintable(QStringLiteral("isPadFile(%1) for %2").arg(QString::number(i), path)));
            pads += pad ? 1 : 0;
        }
        qInfo("libtorrent's paths: %s", qPrintable(native.join(QStringLiteral(" | "))));
        QVERIFY2(pads > 0, "no pad file in the torrent (the case needs them)");
#ifdef Q_OS_WIN
        QVERIFY2(native.first().contains(QLatin1Char('\\')), "libtorrent's paths have '\\' on Windows: the case needs them");
#endif
    }

    // 2. the torrent's list as the search knows it (Other Files Of This Torrent...): with its pad files
    const QList<BundleFile> known = core->search()->knownTorrentFiles(f.btih);
    why = checkPaths(known, Pads::Some);
    QVERIFY2(why.isEmpty(), qPrintable(QStringLiteral("knownTorrentFiles: ") + why));
    why = checkDialog(kTop, known);
    QVERIFY2(why.isEmpty(), qPrintable(QStringLiteral("Select Files of knownTorrentFiles: ") + why));

    // 3. the whole torrent: the row widens to it
    QString whole = tr->downloadHit(bundleHit(f));
    if (whole.isEmpty()) whole = one;
    QVERIFY2(QTest::qWaitFor([&] { return tr->transfer(whole).files.size() >= kFiles.size(); }, 30000), qPrintable(describe(tr->transfer(whole))));
    QVERIFY(waitDone(whole));
    t = tr->transfer(whole);
    qInfo("whole: %s", qPrintable(describe(t)));
    why = checkPaths(t.files, Pads::Either);   // as torrentFiles
    QVERIFY2(why.isEmpty(), qPrintable(QStringLiteral("files: ") + why));
    why = checkDialog(t.name, t.files);
    QVERIFY2(why.isEmpty(), qPrintable(QStringLiteral("Select Files of files: ") + why));
    for (const QString &p : kFiles) QCOMPARE(readFile(inc + QLatin1Char('/') + kTop + QLatin1Char('/') + p), f.data.at(kFiles.indexOf(p)));

    // 4. the problem report: a log line with a file's path, as this system writes it and with '/', names no file
    const report::Scrubber scrub(report::knownNames(core));
    QStringList spellings;
    for (const QString &p : kFiles) {
        const QString rel = kTop + QLatin1Char('/') + p;
        spellings << rel << QDir::toNativeSeparators(rel);
#ifdef Q_OS_WIN
        spellings << QString(rel).replace(QLatin1Char('/'), QLatin1Char('\\'));
#endif
    }
    spellings.removeDuplicates();
    for (const QString &sp : std::as_const(spellings)) {
        const QString line = QStringLiteral("2026-12-15 12:00:00.000 I mx.engine: moved ") + sp + QStringLiteral(" to the incoming folder");
        const QString out = report::Scrubber(scrub).line(line);
        qInfo("report: %s", qPrintable(out));
        for (const QString &w : {QStringLiteral("Ready"), QStringLiteral("Queue"), QStringLiteral("Paused Sources"), QStringLiteral("Shared Pieces"),
                                 QStringLiteral("found every"), QStringLiteral("chosen data"), QStringLiteral("small sample")})
            QVERIFY2(!out.contains(w, Qt::CaseInsensitive), qPrintable(QStringLiteral("%1\n  -> %2\n  still has: %3").arg(line, out, w)));
    }

    // 5. a record of 6.02 on Windows: its paths with '\'. Read again by a core without the BitTorrent plugin (the
    // torrent's state does not come and replace them)
    core->shutdown();
    delete core;
    core = nullptr;
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("winpaths-edit"));
        db.setDatabaseName(profile + QStringLiteral("/octomx.db"));
        QVERIFY2(db.open(), qPrintable(db.lastError().text()));
        QSqlQuery q(db);
        QVERIFY2(q.exec(QStringLiteral("UPDATE downloads SET files = replace(files, '/', '\\\\')")), qPrintable(q.lastError().text()));
        QVERIFY(q.exec(QStringLiteral("SELECT files FROM downloads WHERE id = '%1'").arg(whole)) && q.next());
        qInfo("the record now: %s", qPrintable(q.value(0).toString()));
        QVERIFY(q.value(0).toString().contains(QLatin1String("\\\\")));
        db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("winpaths-edit"));
    core = makeCore(false, nullptr);
    tr = core->transfers();
    QVERIFY(QTest::qWaitFor([&] { return !tr->transfer(whole).id.isEmpty(); }, 10000));
    t = tr->transfer(whole);
    qInfo("read again: %s", qPrintable(describe(t)));
    QVERIFY2(t.files.size() >= kFiles.size(), qPrintable(describe(t)));
#ifdef Q_OS_WIN
    why = checkPaths(t.files, Pads::Either);
    QVERIFY2(why.isEmpty(), qPrintable(QStringLiteral("the record read again: ") + why));
#else
    for (const BundleFile &b : t.files) QVERIFY2(b.path.contains(QLatin1Char('\\')), "a '\\' in a name is kept where it is not a separator");
#endif
    core->shutdown();
    delete core;
}

QTEST_MAIN(TstEngineWinPaths)
#include "tst_engine_winpaths.moc"

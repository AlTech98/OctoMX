// SPDX-License-Identifier: GPL-3.0-or-later
// [part-612] A row of 6.11 that is in the error "file too short": the user ticked a file, libtorrent could not take it
// out of its part file (a piece there only in part, libtorrent 2.1's part_file::export_file reads the whole slot), the
// torrent kept its earlier priorities and saved them in its resume data. After the update the program starts again:
// the row wants the file, the torrent does not. The real BitTorrent plugin on 127.0.0.1, node A seeds, the engine runs
// on node B. Generated content, invented names: "Sample Show/a.bin", "b.bin", "c.bin", 64 KiB pieces; piece 3 holds the
// end of a and the start of b.
//   errorFromBefore  the row fetched a; its part file keeps piece 3's slot only in part (the slot ends 48 KiB short,
//                    no resume data, as after a stop in the middle of that piece). The engine with the repair off
//                    (MX_TEST_PART_PAD=off: as 6.11 did) ticks b: the error comes. Then the program starts again with
//                    the repair: b is downloaded whole, a is unchanged, the row is not in an error
#include <QtTest/QTest>

#include <QtCore/QCryptographicHash>
#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QtEndian>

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

constexpr int kPiece = 64 * 1024;
const QString kTop = QStringLiteral("Sample Show");
const QStringList kNames = {QStringLiteral("a.bin"), QStringLiteral("b.bin"), QStringLiteral("c.bin")};
const QList<qint64> kSizes = {3 * kPiece + 5000, 9 * kPiece + 777, 5 * kPiece + 31};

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

// the one file of that name under dir (searched: the engine may have moved the torrent's folder), or empty
QString findUnder(const QString &dir, const QString &name)
{
    QDirIterator it(dir, {name}, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    return it.hasNext() ? it.next() : QString();
}

bool waitFor(const QString &what, const std::function<bool()> &cond, int ms)
{
    QElapsedTimer t;
    t.start();
    bool ok = cond();
    while (!ok && t.elapsed() < ms) {
        QTest::qWait(50);
        ok = cond();
    }
    qInfo("[wait] %s: %s after %lld ms", qPrintable(what), ok ? "event" : "LIMIT", t.elapsed());
    return ok;
}

} // namespace

class TstEnginePartfile : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { mx::registerMetaTypes(); }
    void errorFromBefore();
};

void TstEnginePartfile::errorFromBefore()
{
    Env env(QStringLiteral("partfile_before"));
    struct Down { Env &e; ~Down() { e.engineDown(true); } } down{env};
    QList<QByteArray> data;
    for (int i = 0; i < kNames.size(); ++i) {
        data << randomBytes(kSizes.at(i), quint32(6120 + i));
        writeFile(env.root + QStringLiteral("/seed/") + kTop + QLatin1Char('/') + kNames.at(i), data.last());
    }
    const QByteArray tor = makeTorrent(env.root + QStringLiteral("/seed/") + kTop);
    const QString tid = idOf(tor);
    const QString torPath = env.root + QStringLiteral("/Sample Show.torrent");
    writeFile(torPath, tor);
    BtNode a(env.root + QStringLiteral("/nodeA"));
    QVERIFY(a.start());
    QString err;
    QCOMPARE(a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err), tid);
    QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(tid).finished; }, 60000));
    env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QString bProfile = env.root + QStringLiteral("/nodeB");
    auto b = std::make_unique<BtNode>(bProfile);
    QVERIFY(b->start());
    // 1. the row fetches a only
    env.engineUp(b->be, b->plugin.get());
    DownloadRequest r;
    r.uri = torPath;
    r.wantedFiles = {0};
    const QString row = env.engine->download(r);
    QVERIFY(waitFor(QStringLiteral("torrent in B's session"), [&] { return b->be->torrents().contains(tid); }, 30000));
    b->ctl->addPeer(tid, a.endpoint());
    QVERIFY(waitFor(QStringLiteral("a downloaded"), [&] { return b->be->snapshot(tid).files.value(0).done == kSizes.at(0); }, 90000));
    QVERIFY(waitFor(QStringLiteral("row done"), [&] { return env.engine->transfer(row).state == TransferState::Completed; }, 60000));
    const int numPieces = b->be->snapshot(tid).numPieces;
    env.engineDown(true);
    b->plugin->stop();
    b.reset();
    // 2. piece 3's slot (the last of the part file) ends 48 KiB short; no resume data: libtorrent checks at the start
    const QString parts = findUnder(env.root + QStringLiteral("/incoming"), QLatin1Char('.') + tid + QStringLiteral(".parts"));
    QVERIFY2(!parts.isEmpty(), "no part file");
    const qint64 header = ((2 + qint64(numPieces)) * 4 + 1023) & ~qint64(1023);
    {
        QFile f(parts);
        QVERIFY(f.open(QIODevice::ReadWrite));
        const QByteArray h = f.read(header);
        QCOMPARE(h.size(), int(header));
        const qint32 slot = qFromBigEndian<qint32>(h.constData() + 8 + 4 * 3);
        QVERIFY2(slot >= 0 && f.size() == header + qint64(slot + 1) * kPiece, qPrintable(QStringLiteral("slot %1 size %2").arg(slot).arg(f.size())));
        QVERIFY(f.resize(header + qint64(slot) * kPiece + 16384));
    }
    QVERIFY(QFile::remove(bProfile + QStringLiteral("/bt/torrents/") + tid + QStringLiteral(".fastresume")));
    // 3. as 6.11: the row's b ticked, the error comes and stays in libtorrent's resume data
    qputenv("MX_TEST_PART_PAD", "off");
    b = std::make_unique<BtNode>(bProfile);
    QVERIFY(b->start());
    QVERIFY(waitFor(QStringLiteral("torrent restored"), [&] { return b->be->torrents().contains(tid) && b->be->snapshot(tid).hasMetadata; }, 30000));
    b->be->setWantedFiles(tid, {0});   // what libtorrent held before the stop
    QVERIFY(waitFor(QStringLiteral("checked, b unwanted"), [&] {
        const TorrentSnapshot s = b->be->snapshot(tid);
        return s.state != TransferState::Verifying && s.files.value(1).priority == 0 && s.files.value(2).priority == 0;
    }, 60000));
    QVERIFY(!b->be->snapshot(tid).have.testBit(3));
    env.engineUp(b->be, b->plugin.get());
    QVERIFY(waitFor(QStringLiteral("row up"), [&] { return !env.engine->transfer(row).id.isEmpty(); }, 30000));
    env.engine->setWantedFiles(row, {0, 1});
    QVERIFY(waitFor(QStringLiteral("the error of 6.11"), [&] { return b->be->snapshot(tid).state == TransferState::Error; }, 30000));
    QTest::qWait(3000);
    QCOMPARE(b->be->snapshot(tid).state, TransferState::Error);   // it stays (the snapshot shows the wish, not libtorrent's)
    env.engineDown(true);
    b->plugin->stop();
    b.reset();
    qunsetenv("MX_TEST_PART_PAD");
    // 4. the program of now starts: b comes whole, the row is not in an error
    b = std::make_unique<BtNode>(bProfile);
    QVERIFY(b->start());
    QVERIFY(waitFor(QStringLiteral("torrent restored"), [&] { return b->be->torrents().contains(tid) && b->be->snapshot(tid).hasMetadata; }, 30000));
    QCOMPARE(b->be->snapshot(tid).files.value(1).priority, 0);   // libtorrent's resume data: the tick was not taken
    env.engineUp(b->be, b->plugin.get());
    b->ctl->addPeer(tid, a.endpoint());
    const bool whole = waitFor(QStringLiteral("b downloaded"), [&] { return b->be->snapshot(tid).files.value(1).done == kSizes.at(1); }, 90000);
    const TorrentSnapshot s = b->be->snapshot(tid);
    QVERIFY2(whole, qPrintable(QStringLiteral("b: %1 bytes, priority %2, \"%3\"; row state %4 \"%5\"")
                                   .arg(s.files.value(1).done)
                                   .arg(s.files.value(1).priority)
                                   .arg(s.errorText)
                                   .arg(int(env.engine->transfer(row).state))
                                   .arg(QString(env.engine->transfer(row).statusText))));
    QVERIFY(waitFor(QStringLiteral("row done"), [&] { return env.engine->transfer(row).state == TransferState::Completed; }, 60000));
    for (int i : {0, 1}) {
        const QString p = findUnder(env.root + QStringLiteral("/incoming"), kNames.at(i));
        QVERIFY2(!p.isEmpty(), qPrintable(kNames.at(i)));
        QCOMPARE(readFile(p), data.at(i));
    }
    QVERIFY(findUnder(env.root + QStringLiteral("/incoming"), kNames.at(2)).isEmpty());
    QCOMPARE(b->be->snapshot(tid).files.value(2).priority, 0);
    env.engineDown(true);
    b->plugin->stop();
}

QTEST_GUILESS_MAIN(TstEnginePartfile)
#include "tst_engine_partfile.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-612] the rig of tst_engine_exist and tst_engine_exist2: node A seeds a generated folder torrent of three files (16 KiB
// pieces, so that files share pieces) and a torrent of one file; the engine runs on node B. A user's file is compared byte
// for byte and with its modification time. Generated content, invented names.
#pragma once

#include <QtTest/QTest>

#include <functional>
#include <memory>

#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtTest/QSignalSpy>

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

const QString kTorrentName = QStringLiteral("Sample Show Season 2");
const QStringList kFiles = {QStringLiteral("Sample Show 2x01 Start.bin"), QStringLiteral("Sample Show 2x02 Middle.bin"),
                            QStringLiteral("Sample Show 2x03 End.bin")};
const QList<qint64> kSizes = {300 * 1000 + 11, 200 * 1000 + 5, 150 * 1000 + 3};
const QString kSingle = QStringLiteral("Sample Single Clip.bin");
constexpr qint64 kSingleSize = 120 * 1000 + 9;
constexpr int kPiece = 16384;
const QDateTime kOld = QDateTime(QDate(2021, 3, 4), QTime(5, 6, 7), QTimeZone::UTC);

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

QString magnetOf(const QString &tid, const QString &dn) { return QStringLiteral("magnet:?xt=urn:btih:%1&dn=%2").arg(tid, QString::fromLatin1(QUrl::toPercentEncoding(dn))); }

QStringList entriesUnder(const QString &dir)
{
    QStringList out;
    QDirIterator it(dir, QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        const QFileInfo fi(p);
        out << (fi.isDir() ? QDir(dir).relativeFilePath(p) + QLatin1Char('/') : QStringLiteral("%1 %2").arg(QDir(dir).relativeFilePath(p)).arg(fi.size()));
    }
    out.sort();
    return out;
}

bool waitEvent(const QString &what, const std::function<bool()> &cond, int ms = 60000)
{
    QElapsedTimer t;
    t.start();
    bool ok = cond();
    while (!ok && t.elapsed() < ms) {
        QTest::qWait(20);
        ok = cond();
    }
    qInfo("[wait] %s: %s after %lld ms", qPrintable(what), ok ? "event" : "LIMIT", t.elapsed());
    return ok;
}

// a user's file: its bytes and its time, checked byte for byte later
struct UserFile {
    QString path;
    QByteArray data;
    void put(const QString &p, const QByteArray &d)
    {
        path = p;
        data = d;
        writeFile(p, d);
        QFile f(p);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(kOld, QFileDevice::FileModificationTime));
    }
    void verifySame() const
    {
        QVERIFY2(QFileInfo::exists(path), qPrintable(QStringLiteral("gone: ") + path));
        const QByteArray now = readFile(path);
        QCOMPARE(now.size(), data.size());
        QVERIFY2(now == data, qPrintable(QStringLiteral("changed: ") + path));
        QCOMPARE(QFileInfo(path).lastModified().toUTC(), kOld);
    }
};

class Rig {
public:
    // withLibrary: the library runs and shares the incoming folder; limitLan: B's rate limits hold for A on the loopback
    // ([mine-612])
    explicit Rig(const QString &name, bool withLibrary = false, bool limitLan = false)
        : env(name, withLibrary), a(env.root + QStringLiteral("/nodeA")), b(env.root + QStringLiteral("/nodeB"), limitLan)
    {
        for (int i = 0; i < kFiles.size(); ++i) {
            data << randomBytes(kSizes.at(i), quint32(6100 + i));
            writeFile(env.root + QStringLiteral("/seed/") + kTorrentName + QLatin1Char('/') + kFiles.at(i), data.last());
        }
        tor = makeTorrent(env.root + QStringLiteral("/seed/") + kTorrentName);
        tid = idOf(tor);
        singleData = randomBytes(kSingleSize, 6199);
        writeFile(env.root + QStringLiteral("/seed/") + kSingle, singleData);
        single = makeTorrent(env.root + QStringLiteral("/seed/") + kSingle);
        singleTid = idOf(single);
        inc = env.root + QStringLiteral("/incoming");
    }
    bool up()
    {
        if (!a.start() || !b.start()) return false;
        QString err;
        a.be->addTorrent(QString(), tor, env.root + QStringLiteral("/seed"), false, {}, &err);
        a.be->addTorrent(QString(), single, env.root + QStringLiteral("/seed"), false, {}, &err);
        if (!QTest::qWaitFor([&] { return a.be->snapshot(tid).finished && a.be->snapshot(singleTid).finished; }, 60000)) return false;
        engineUp();
        return true;
    }
    void engineUp()
    {
        env.engineUp(b.be, b.plugin.get());
#ifdef MX_BT_NAMES_GATE
        found = std::make_unique<QSignalSpy>(env.engine.get(), &TransferService::existingFilesFound);
#endif
    }
    bool peer(const QString &id)
    {
        if (!waitEvent(QStringLiteral("torrent %1 in B's session").arg(id.left(8)), [&] { return b.be->torrents().contains(id); }, 30000)) return false;
        b.ctl->addPeer(id, a.endpoint());
        return true;
    }
    QString start(const DownloadRequest &q, bool window)
    {
#ifdef MX_BT_NAMES_GATE
        if (window) env.engine->setStartMode(int(IfExists::Ask), false);
        const QString id = env.engine->download(q);
        env.engine->clearStartMode();
        return id;
#else
        Q_UNUSED(window)
        return env.engine->download(q);   // 6.11: built against it, the red runs before the change
#endif
    }
    DownloadRequest magnet(const QList<int> &want = {}) const
    {
        DownloadRequest r;
        r.uri = magnetOf(tid, kTorrentName);
        r.wantedFiles = want;
        return r;
    }
    // [mine-612] the folder torrent from its .torrent file: its files are known without a peer
    DownloadRequest torrentFile(const QList<int> &want = {})
    {
        const QString p = env.root + QStringLiteral("/Sample Show Season 2.torrent");
        if (!QFileInfo::exists(p)) writeFile(p, tor);
        DownloadRequest r;
        r.uri = p;
        r.wantedFiles = want;
        return r;
    }
    DownloadRequest singleFile()
    {
        const QString p = env.root + QStringLiteral("/Sample Single Clip.torrent");
        if (!QFileInfo::exists(p)) writeFile(p, single);
        DownloadRequest r;
        r.uri = p;
        return r;
    }
    QString row(const QString &id) const
    {
        const TransferInfo t = env.engine->transfer(id);
#ifdef MX_BT_NAMES_GATE
        const int wait = t.existWait;
        const QString files = t.existFiles.join(QLatin1String(", "));
#else
        const int wait = -1;
        const QString files;
#endif
        return QStringLiteral("[state %1 \"%2\" exist %3 files %4; A sent %5/%6; incoming: %7]")
            .arg(int(t.state))
            .arg(QString(t.statusText))
            .arg(wait)
            .arg(files)
            .arg(a.be->snapshot(tid).uploadedBytes)
            .arg(a.be->snapshot(singleTid).uploadedBytes)
            .arg(entriesUnder(inc).join(QLatin1String(", ")));
    }
    bool waitDone(const QString &id, int ms = 120000)
    {
        return waitEvent(QStringLiteral("download complete"), [&] { return env.engine->transfer(id).state == TransferState::Completed; }, ms);
    }
#ifdef MX_BT_NAMES_GATE
    bool waitAsks(const QString &id, int ms = 90000)
    {
        return waitEvent(QStringLiteral("it waits for the answer"), [&] { return env.engine->transfer(id).existWait == 2; }, ms);
    }
#endif
    // nothing moves from A for `ms`
    void verifyQuiet(int ms, const QString &t)
    {
        QElapsedTimer e;
        e.start();
        while (e.elapsed() < ms) {
            QCOMPARE(a.be->snapshot(t).uploadedBytes, qint64(0));
            QCOMPARE(b.be->snapshot(t).totalDone, qint64(0));
            QTest::qWait(100);
        }
    }
    QString inTorrent(int i, const QString &top = kTorrentName) const { return inc + QLatin1Char('/') + top + QLatin1Char('/') + kFiles.at(i); }

    Env env;
    BtNode a, b;
    QList<QByteArray> data;
    QByteArray tor, single, singleData;
    QString tid, singleTid, inc;
    std::unique_ptr<QSignalSpy> found;
};

} // namespace

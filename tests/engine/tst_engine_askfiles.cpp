// SPDX-License-Identifier: GPL-3.0-or-later
// [ask-files] A torrent of several files that the user starts fetches only its file list; nothing of its data is
// downloaded and no file or folder of it is made until the user has chosen its files (DownloadRequest::askFiles,
// TransferService::filesToChoose, Download::choosingFiles). The real BitTorrent plugin on 127.0.0.1: node A seeds a
// generated folder torrent of three files (and a torrent of one file), the engine runs on node B; A is a fast peer
// on the loopback, so a window in which B may fetch data would show as bytes A sent. Generated content, invented names.
//   magnetWaitsWithoutData   a magnet link: the list comes, the row waits; A sent nothing, nothing on the disk; then
//                            two of the three files are chosen and only they are downloaded
//   torrentFileWaitsWithoutData  the same for a .torrent file; every file chosen
//   pauseResumeKeepsWaiting  pause and resume a waiting row: it still waits, still nothing
//   restartKeepsWaiting      a clean restart of the engine: it still waits (the backend's torrent stays held)
//   restartKeepsWaiting(crash)  an end of the engine without shutdown (only what was persisted survives): the same
//   killedWhileWaiting       the program killed (SIGKILL, a child process: engine and BitTorrent session) while the row
//                            waits; started again on the same profile: it waits, nothing comes before the choice
//   choiceBeforeList         every file chosen before the list came: downloads all of them once it is there
//   settingOffDownloadsAll   transfers/askTorrentFiles off: every file at once, as before
//   apiUnchanged             a request without askFiles (the local API): every file at once
//   singleFileNoAsk          a torrent of one file: downloads without asking
//   waitingHoldsNoSlot       with one download at a time, a waiting row does not keep another one queued
//   widenAsks                the whole torrent asked for while one file of it is here: the user is asked with the row's
//                            present choice ticked [mine-614], nothing added
//   oldRecordContinues       a running download of 6.02 (no "askFiles" in its state) after the update: goes on
//   padFilesNotListed        [small-611] a torrent with pad files of other names (BitComet's, and ".____padding_file/1"
//                            with the attribute "p"): the row lists its three real files with the torrent's indexes
//                            0, 2 and 4; the files chosen by those indexes are downloaded, nothing of a pad file
#include <QtTest/QTest>

#include <functional>

#include <QtCore/QCryptographicHash>
#include <QtCore/QDirIterator>
#include <QtCore/QElapsedTimer>
#include <QtCore/QProcess>

#include <csignal>
#include <cstdio>
#include <cstring>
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
const QList<qint64> kSizes = {3 * 1000 * 1000 + 11, 2 * 1000 * 1000 + 5, 1500 * 1000 + 3};
const QString kSingle = QStringLiteral("Sample Single Clip.bin");
constexpr qint64 kSingleSize = 1200 * 1000 + 9;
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

// every file and folder under dir: "<relative path>[/] <size>"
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

// what of the torrent's names is under dir (files or folders named as the torrent or one of its files)
QStringList torrentEntriesUnder(const QString &dir)
{
    QStringList out;
    for (const QString &e : entriesUnder(dir)) {
        bool ours = e.contains(kTorrentName);
        for (const QString &n : kFiles) ours = ours || e.contains(n);
        if (ours) out << e;
    }
    return out;
}

struct Fixture {
    QList<QByteArray> data;
    QByteArray tor, single;
    QString tid, singleTid;
    QByteArray btih;
    qint64 total = 0;
};

Fixture makeFixture(const QString &root)
{
    Fixture f;
    for (int i = 0; i < kFiles.size(); ++i) {
        f.data << randomBytes(kSizes.at(i), quint32(9100 + i));
        writeFile(root + QStringLiteral("/seed/") + kTorrentName + QLatin1Char('/') + kFiles.at(i), f.data.last());
        f.total += kSizes.at(i);
    }
    f.tor = makeTorrent(root + QStringLiteral("/seed/") + kTorrentName);
    f.tid = idOf(f.tor);
    f.btih = QByteArray::fromHex(f.tid.toLatin1());
    writeFile(root + QStringLiteral("/seed/") + kSingle, randomBytes(kSingleSize, 9199));
    f.single = makeTorrent(root + QStringLiteral("/seed/") + kSingle);
    f.singleTid = idOf(f.single);
    return f;
}

QString magnetOf(const QString &tid, const QString &dn) { return QStringLiteral("magnet:?xt=urn:btih:%1&dn=%2").arg(tid, QString::fromLatin1(QUrl::toPercentEncoding(dn))); }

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

// [small-611] a torrent of three files with a pad file after the first and the second, as other programs make them:
// BitComet's name (libtorrent knows it by the name) and an older creator's ".____padding_file/1" with the attribute "p".
// Indexes: the files 0, 2, 4, the pads 1 and 3. The data of the three files is written under root/seed/<name>
struct PadTorrent {
    QByteArray tor;
    QString tid;
    QList<QByteArray> data;
};
const QString kPadName = QStringLiteral("Sample Padded Set");
const QStringList kPadFiles = {QStringLiteral("Sample Padded One.bin"), QStringLiteral("Sample Padded Two.bin"), QStringLiteral("Sample Padded Three.bin")};
PadTorrent makePadTorrent(const QString &root)
{
    PadTorrent t;
    const QList<qint64> sizes = {40000 + 7, 30000 + 3, 20000 + 1};
    QByteArray stream;
    lt::entry::list_type files;
    for (int i = 0; i < kPadFiles.size(); ++i) {
        t.data << randomBytes(sizes.at(i), quint32(9300 + i));
        writeFile(root + QStringLiteral("/seed/") + kPadName + QLatin1Char('/') + kPadFiles.at(i), t.data.last());
        stream += t.data.last();
        lt::entry f(lt::entry::dictionary_t);
        f["length"] = sizes.at(i);
        f["path"] = lt::entry::list_type{lt::entry(kPadFiles.at(i).toStdString())};
        files.push_back(f);
        if (i == kPadFiles.size() - 1) break;
        const qint64 pad = kPiece - stream.size() % kPiece;
        stream += QByteArray(int(pad), '\0');
        lt::entry p(lt::entry::dictionary_t);
        p["length"] = pad;
        if (i == 0) {
            p["path"] = lt::entry::list_type{lt::entry("_____padding_file_0_if you see this file, please update to BitComet 0.85 or above____")};
        } else {
            p["path"] = lt::entry::list_type{lt::entry(".____padding_file"), lt::entry("1")};
            p["attr"] = "p";
        }
        files.push_back(p);
    }
    std::string pieces;
    for (qsizetype at = 0; at < stream.size(); at += kPiece)
        pieces += QCryptographicHash::hash(stream.mid(at, kPiece), QCryptographicHash::Sha1).toStdString();
    lt::entry info(lt::entry::dictionary_t);
    info["name"] = kPadName.toStdString();
    info["piece length"] = kPiece;
    info["pieces"] = pieces;
    info["files"] = files;
    lt::entry top(lt::entry::dictionary_t);
    top["info"] = info;
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), top);
    t.tor = QByteArray(out.data(), int(out.size()));
    t.tid = idOf(t.tor);
    return t;
}

void verifyNothing(BtNode &a, BtNode &b, const Fixture &f, const QString &root, int ms, bool disk = true);

class Rig {
public:
    explicit Rig(const QString &name) : env(name), a(env.root + QStringLiteral("/nodeA")), b(env.root + QStringLiteral("/nodeB"))
    {
        f = makeFixture(env.root);
        inc = env.root + QStringLiteral("/incoming");
        incomplete = env.root + QStringLiteral("/incomplete");
        env.settings.setValue(QString(keys::transfers::AskTorrentFiles), true);
    }
    bool up(bool withEngine = true)
    {
        if (!a.start() || !b.start()) return false;
        QString err;
        a.be->addTorrent(QString(), f.tor, env.root + QStringLiteral("/seed"), false, {}, &err);
        a.be->addTorrent(QString(), f.single, env.root + QStringLiteral("/seed"), false, {}, &err);
        if (!QTest::qWaitFor([&] { return a.be->snapshot(f.tid).finished && a.be->snapshot(f.singleTid).finished; }, 60000)) return false;
        ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
        if (withEngine) engineUp();
        return true;
    }
    void engineUp()
    {
        env.engineUp(b.be, b.plugin.get());
        asked = std::make_unique<QSignalSpy>(env.engine.get(), &TransferService::filesToChoose);
    }
    // the torrent in B's session gets A as its peer (no DHT, no tracker)
    bool peer(const QString &tid)
    {
        if (!waitEvent(QStringLiteral("torrent %1 in B's session").arg(tid.left(8)), [&] { return b.be->torrents().contains(tid); }, 30000)) return false;
        b.ctl->addPeer(tid, a.endpoint());
        return true;
    }
    DownloadRequest magnetRequest(bool ask) const
    {
        DownloadRequest r;
        r.uri = magnetOf(f.tid, kTorrentName);
        r.askFiles = ask;
        return r;
    }
    QString torrentFilePath()
    {
        const QString p = env.root + QStringLiteral("/Sample Show Season 2.torrent");
        if (!QFileInfo::exists(p)) writeFile(p, f.tor);
        return p;
    }
    qint64 sentByA(const QString &tid) const { return a.be->snapshot(tid).uploadedBytes; }
    qint64 heldByB(const QString &tid) const { return b.be->snapshot(tid).totalDone; }
    QString row(const QString &id) const
    {
        const TransferInfo t = env.engine->transfer(id);
        return QStringLiteral("[state %1 \"%2\" choose %3 files %4 done %5; A sent %6, B holds %7]")
            .arg(int(t.state))
            .arg(QString(t.statusText))
            .arg(t.chooseFiles)
            .arg(t.files.size())
            .arg(t.done)
            .arg(sentByA(f.tid))
            .arg(heldByB(f.tid));
    }
    bool waitWaiting(const QString &id, int ms = 90000)
    {
        return waitEvent(QStringLiteral("row waits for the choice"), [&] { return env.engine->transfer(id).chooseFiles == 2; }, ms);
    }
    // nothing of the torrent's data moved and nothing of it is on B's disk, over `ms` (A keeps being its peer)
    void verifyNothingFor(int ms, bool disk = true) { verifyNothing(a, b, f, env.root, ms, disk); }
    void verifyFiles(const QList<int> &wanted)
    {
        for (int i = 0; i < kFiles.size(); ++i) {
            const QString p = inc + QLatin1Char('/') + kTorrentName + QLatin1Char('/') + kFiles.at(i);
            if (wanted.contains(i)) {
                QVERIFY2(QFileInfo::exists(p), qPrintable(entriesUnder(inc).join(QLatin1String(", "))));
                QCOMPARE(readFile(p), f.data.at(i));
            } else {
                QVERIFY2(!QFileInfo::exists(p), qPrintable(QStringLiteral("not chosen, but here: ") + kFiles.at(i)));
            }
        }
    }

    Env env;
    BtNode a, b;
    Fixture f;
    QString inc, incomplete;
    TestPlugin *ed = nullptr;
    std::unique_ptr<QSignalSpy> asked;
};

// nothing of the torrent's data moved and nothing of it is on B's disk, over `ms`
void verifyNothing(BtNode &a, BtNode &b, const Fixture &f, const QString &root, int ms, bool disk)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCOMPARE(a.be->snapshot(f.tid).uploadedBytes, qint64(0));
        QCOMPARE(b.be->snapshot(f.tid).totalDone, qint64(0));
        if (disk) {
            const QStringList here = torrentEntriesUnder(root + QStringLiteral("/incoming")) + torrentEntriesUnder(root + QStringLiteral("/incomplete"))
                                     + torrentEntriesUnder(b.profile);
            QVERIFY2(here.isEmpty(), qPrintable(QStringLiteral("on the disk after %1 ms: ").arg(t.elapsed()) + here.join(QLatin1String(", "))));
        }
        QTest::qWait(100);
    }
}

// the program that is killed: the engine on node B asks for the torrent, gets its list from A and waits; then SIGKILL
int childKilled(const QString &name, const QString &endpoint)
{
    Env env(name, false, true);
    env.settings.setValue(QString(keys::transfers::AskTorrentFiles), true);
    const Fixture f = makeFixture(env.root);
    BtNode b(env.root + QStringLiteral("/nodeB"));
    if (!b.start()) return 2;
    env.engineUp(b.be, b.plugin.get());
    DownloadRequest r;
    r.uri = magnetOf(f.tid, kTorrentName);
    r.askFiles = true;
    const QString id = env.engine->download(r);
    if (!QTest::qWaitFor([&] { return b.be->torrents().contains(f.tid); }, 30000)) return 3;
    b.ctl->addPeer(f.tid, endpoint);
    if (!QTest::qWaitFor([&] { return env.engine->transfer(id).chooseFiles == 2; }, 90000)) return 4;
    std::printf("WAITING %s\n", qPrintable(id));
    std::fflush(stdout);
#ifdef Q_OS_UNIX
    ::raise(SIGKILL);
#endif
    return 5;
}

} // namespace

class TestAskFiles : public QObject {
    Q_OBJECT
private slots:
    void magnetWaitsWithoutData()
    {
        Rig r(QStringLiteral("ask_magnet"));
        QVERIFY(r.up());
        const QString id = r.env.engine->download(r.magnetRequest(true));
        QVERIFY(!id.isEmpty());
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 1);
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(r.waitWaiting(id), qPrintable(r.row(id)));
        QCOMPARE(r.asked->size(), 1);
        QCOMPARE(r.asked->first().value(0).toString(), id);
        const TransferInfo t = r.env.engine->transfer(id);
        QCOMPARE(t.files.size(), 3);
        QCOMPARE(t.state, TransferState::Queued);
        QCOMPARE(QString(t.statusText), QStringLiteral("Waiting: choose its files"));
        r.verifyNothingFor(5000);
        if (QTest::currentTestFailed()) return;
        r.env.engine->setWantedFiles(id, {0, 2});
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 0);
        r.verifyFiles({0, 2});
    }

    void torrentFileWaitsWithoutData()
    {
        Rig r(QStringLiteral("ask_torrentfile"));
        QVERIFY(r.up());
        DownloadRequest q;
        q.uri = r.torrentFilePath();
        q.askFiles = true;
        const QString id = r.env.engine->download(q);
        QVERIFY(!id.isEmpty());
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(r.waitWaiting(id), qPrintable(r.row(id)));
        r.verifyNothingFor(5000);
        if (QTest::currentTestFailed()) return;
        r.env.engine->setWantedFiles(id, {});
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        r.verifyFiles({0, 1, 2});
    }

    void pauseResumeKeepsWaiting()
    {
        Rig r(QStringLiteral("ask_pause"));
        QVERIFY(r.up());
        const QString id = r.env.engine->download(r.magnetRequest(true));
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(r.waitWaiting(id), qPrintable(r.row(id)));
        r.env.engine->pause(id);
        QTRY_COMPARE_WITH_TIMEOUT(r.env.engine->transfer(id).state, TransferState::Paused, 10000);
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 2);
        r.env.engine->resume(id);
        QTRY_COMPARE_WITH_TIMEOUT(QString(r.env.engine->transfer(id).statusText), QStringLiteral("Waiting: choose its files"), 10000);
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 2);
        r.verifyNothingFor(4000);
        if (QTest::currentTestFailed()) return;
        // paused, then chosen: it stays paused and fetches nothing until resumed
        r.env.engine->pause(id);
        r.env.engine->setWantedFiles(id, {1});
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 0);
        r.verifyNothingFor(3000, false);   // chosen: libtorrent may make the chosen file, but fetches nothing while paused
        if (QTest::currentTestFailed()) return;
        r.env.engine->resume(id);
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        r.verifyFiles({1});
    }

    void restartKeepsWaiting_data()
    {
        QTest::addColumn<bool>("clean");
        QTest::newRow("restart") << true;
        QTest::newRow("crash") << false;
    }
    void restartKeepsWaiting()
    {
        QFETCH(bool, clean);
        Rig r(clean ? QStringLiteral("ask_restart") : QStringLiteral("ask_crash"));
        QVERIFY(r.up());
        const QString id = r.env.engine->download(r.magnetRequest(true));
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(r.waitWaiting(id), qPrintable(r.row(id)));
        r.env.engineDown(clean);
        r.engineUp();
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 2);
        QCOMPARE(r.env.engine->transfer(id).files.size(), 3);
        QTRY_COMPARE_WITH_TIMEOUT(QString(r.env.engine->transfer(id).statusText), QStringLiteral("Waiting: choose its files"), 10000);
        b_addPeerAgain(r);
        r.verifyNothingFor(5000);
        if (QTest::currentTestFailed()) return;
        QCOMPARE(r.asked->size(), 0);   // a restart does not open the window again: the row says it
        r.env.engine->setWantedFiles(id, {0});
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        r.verifyFiles({0});
    }

    void choiceBeforeList()
    {
        Rig r(QStringLiteral("ask_early"));
        QVERIFY(r.up());
        const QString id = r.env.engine->download(r.magnetRequest(true));
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 1);
        r.env.engine->setWantedFiles(id, {});   // every file, before any peer
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 0);
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        QCOMPARE(r.asked->size(), 0);
        r.verifyFiles({0, 1, 2});
    }

    void settingOffDownloadsAll()
    {
        Rig r(QStringLiteral("ask_off"));
        r.env.settings.setValue(QString(keys::transfers::AskTorrentFiles), false);
        QVERIFY(r.up());
        const QString id = r.env.engine->download(r.magnetRequest(true));
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 0);
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        QCOMPARE(r.asked->size(), 0);
        r.verifyFiles({0, 1, 2});
    }

    void apiUnchanged()
    {
        Rig r(QStringLiteral("ask_api"));
        QVERIFY(r.up());
        const QString id = r.env.engine->download(r.magnetRequest(false));   // as core/stream/download_api.cpp asks
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 0);
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        QCOMPARE(r.asked->size(), 0);
        r.verifyFiles({0, 1, 2});
    }

    void singleFileNoAsk()
    {
        Rig r(QStringLiteral("ask_single"));
        QVERIFY(r.up());
        DownloadRequest q;
        q.uri = magnetOf(r.f.singleTid, kSingle);
        q.askFiles = true;
        const QString id = r.env.engine->download(q);
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 1);
        QVERIFY(r.peer(r.f.singleTid));
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        QCOMPARE(r.asked->size(), 0);
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 0);
    }

    void waitingHoldsNoSlot()
    {
        Rig r(QStringLiteral("ask_slot"));
        r.env.settings.setValue(QString(keys::transfers::MaxDownloads), 1);
        QVERIFY(r.up());
        const QString id = r.env.engine->download(r.magnetRequest(true));
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(r.waitWaiting(id), qPrintable(r.row(id)));
        DownloadRequest q;
        q.uri = magnetOf(r.f.singleTid, kSingle);
        const QString other = r.env.engine->download(q);
        QVERIFY(r.peer(r.f.singleTid));
        QVERIFY2(waitEvent(QStringLiteral("the other download complete"), [&] { return r.env.engine->transfer(other).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(other)));
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 2);
        r.verifyNothingFor(1000);
    }

    void widenAsks()
    {
        Rig r(QStringLiteral("ask_widen"));
        QVERIFY(r.up());
        DownloadRequest one = r.magnetRequest(false);
        one.name = kTorrentName;
        one.hashes.btih = r.f.btih;
        one.wantedFiles = {0};
        const QString id = r.env.engine->download(one);
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        DownloadRequest whole = r.magnetRequest(true);
        whole.name = kTorrentName;
        whole.hashes.btih = r.f.btih;
        QCOMPARE(r.env.engine->download(whole), id);
        QCOMPARE(r.asked->size(), 1);
        QCOMPARE(r.asked->first().value(0).toString(), id);
        // [mine-614] the window shows what the row wants now (before: every file ticked, which OK would have added)
        QCOMPARE(r.asked->first().value(1).value<QList<int>>(), QList<int>({0}));
        QTest::qWait(2000);
        QCOMPARE(r.env.engine->transfer(id).state, TransferState::Completed);
        r.verifyFiles({0});
        // without the window's flag (the local API): widened at once, as before
        whole.askFiles = false;
        QCOMPARE(r.env.engine->download(whole), id);
        QVERIFY2(waitEvent(QStringLiteral("whole torrent complete"), [&] {
                     const TransferInfo t = r.env.engine->transfer(id);
                     return t.state == TransferState::Completed && t.size == r.f.total;
                 }, 120000), qPrintable(r.row(id)));
        r.verifyFiles({0, 1, 2});
    }

    void oldRecordContinues()
    {
        // 6.02 had no choice: its running downloads have no "askFiles" in their state and go on after the update
        Rig r(QStringLiteral("ask_update"));
        QVERIFY(r.up());
        const QString id = r.env.engine->download(r.magnetRequest(false));
        QVERIFY(r.peer(r.f.tid));
        QVERIFY2(waitEvent(QStringLiteral("some data"), [&] { return r.heldByB(r.f.tid) > 0; }, 60000), qPrintable(r.row(id)));
        r.env.engineDown(true);
        r.engineUp();
        QCOMPARE(r.env.engine->transfer(id).chooseFiles, 0);
        b_addPeerAgain(r);
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        QCOMPARE(r.asked->size(), 0);
        r.verifyFiles({0, 1, 2});
    }

    void killedWhileWaiting()
    {
#ifndef Q_OS_UNIX
        QSKIP("SIGKILL of a child process: Linux and macOS");
#else
        const QString name = QStringLiteral("ask_kill");
        const QString root = testRoot() + QLatin1Char('/') + name;
        QDir(root).removeRecursively();
        QDir().mkpath(root);
        const Fixture f = makeFixture(root);
        BtNode a(root + QStringLiteral("/nodeA"));
        QVERIFY(a.start());
        QString err;
        a.be->addTorrent(QString(), f.tor, root + QStringLiteral("/seed"), false, {}, &err);
        QVERIFY(QTest::qWaitFor([&] { return a.be->snapshot(f.tid).finished; }, 60000));
        QProcess child;
        child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--child"), name, a.endpoint()});
        QVERIFY(child.waitForFinished(180000));
        const QByteArray out = child.readAllStandardOutput();
        QVERIFY2(child.exitStatus() == QProcess::CrashExit && out.contains("WAITING"), out.constData());
        const QString id = QString::fromLatin1(out.mid(out.indexOf("WAITING ") + 8).trimmed());
        // started again on the same profile: the row, the database and the BitTorrent session of the killed program
        Env env(name, false, true);
        env.settings.setValue(QString(keys::transfers::AskTorrentFiles), true);
        BtNode b(root + QStringLiteral("/nodeB"));
        QVERIFY(b.start());
        env.engineUp(b.be, b.plugin.get());
        QSignalSpy asked(env.engine.get(), &TransferService::filesToChoose);
        QVERIFY2(!env.engine->transfer(id).id.isEmpty(), qPrintable(id));
        QVERIFY(waitEvent(QStringLiteral("torrent in B's session"), [&] { return b.be->torrents().contains(f.tid); }, 30000));
        b.ctl->addPeer(f.tid, a.endpoint());
        // the last state written before the kill: it waits (2), or it fetches the list again and then waits
        QVERIFY2(waitEvent(QStringLiteral("row waits for the choice"), [&] { return env.engine->transfer(id).chooseFiles == 2; }, 90000),
                 qPrintable(QStringLiteral("choose %1").arg(env.engine->transfer(id).chooseFiles)));
        verifyNothing(a, b, f, root, 5000);
        if (QTest::currentTestFailed()) return;
        env.engine->setWantedFiles(id, {2});
        QVERIFY(waitEvent(QStringLiteral("download complete"), [&] { return env.engine->transfer(id).state == TransferState::Completed; }, 120000));
        QCOMPARE(readFile(root + QStringLiteral("/incoming/") + kTorrentName + QLatin1Char('/') + kFiles.at(2)), f.data.at(2));
        QVERIFY(!QFileInfo::exists(root + QStringLiteral("/incoming/") + kTorrentName + QLatin1Char('/') + kFiles.at(0)));
        QVERIFY(!QFileInfo::exists(root + QStringLiteral("/incoming/") + kTorrentName + QLatin1Char('/') + kFiles.at(1)));
#endif
    }

    void padFilesNotListed()
    {
        Rig r(QStringLiteral("ask_pads"));
        QVERIFY(r.up());
        const PadTorrent pt = makePadTorrent(r.env.root);
        QVERIFY(!pt.tid.isEmpty());
        QString err;
        r.a.be->addTorrent(QString(), pt.tor, r.env.root + QStringLiteral("/seed"), false, {}, &err);
        QVERIFY2(waitEvent(QStringLiteral("A seeds the padded torrent"), [&] { return r.a.be->snapshot(pt.tid).finished; }), qPrintable(err));
        const QString path = r.env.root + QStringLiteral("/Sample Padded Set.torrent");
        writeFile(path, pt.tor);
        DownloadRequest q;
        q.uri = path;
        q.askFiles = true;
        const QString id = r.env.engine->download(q);
        QVERIFY(!id.isEmpty());
        QVERIFY(r.peer(pt.tid));
        QVERIFY2(r.waitWaiting(id), qPrintable(r.row(id)));
        const TransferInfo t = r.env.engine->transfer(id);
        QStringList listed;
        for (const BundleFile &f : t.files) listed << QStringLiteral("%1 %2 %3").arg(f.index).arg(f.path).arg(f.size);
        QCOMPARE(listed, QStringList({QStringLiteral("0 %1/%2 40007").arg(kPadName, kPadFiles.at(0)),
                                      QStringLiteral("2 %1/%2 30003").arg(kPadName, kPadFiles.at(1)),
                                      QStringLiteral("4 %1/%2 20001").arg(kPadName, kPadFiles.at(2))}));
        QVERIFY(t.isBundle);
        r.env.engine->setWantedFiles(id, {0, 4});
        QVERIFY2(waitEvent(QStringLiteral("download complete"), [&] { return r.env.engine->transfer(id).state == TransferState::Completed; }, 120000),
                 qPrintable(r.row(id)));
        const QString dir = r.inc + QLatin1Char('/') + kPadName + QLatin1Char('/');
        QCOMPARE(readFile(dir + kPadFiles.at(0)), pt.data.at(0));
        QCOMPARE(readFile(dir + kPadFiles.at(2)), pt.data.at(2));
        QVERIFY(!QFileInfo::exists(dir + kPadFiles.at(1)));
        for (const QString &e : entriesUnder(r.inc)) QVERIFY2(!e.contains(QLatin1String("padding")), qPrintable(e));
        QCOMPARE(r.env.engine->transfer(id).size, qint64(40007 + 20001));
    }

private:
    static void b_addPeerAgain(Rig &r)
    {
        if (r.b.be->torrents().contains(r.f.tid)) r.b.ctl->addPeer(r.f.tid, r.a.endpoint());
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    registerMetaTypes();
    if (argc >= 4 && std::strcmp(argv[1], "--child") == 0)
        return childKilled(QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
    TestAskFiles tc;
    return QTest::qExec(&tc, argc, argv);
}
#include "tst_engine_askfiles.moc"

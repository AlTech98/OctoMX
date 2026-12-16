// SPDX-License-Identifier: GPL-3.0-or-later
// Soulseek and the download engine. Nothing on this network carries a hash, so:
//  * a file without any hash comes from one user only, never mixed from two;
//  * next to networks with hashes a Soulseek copy is a candidate: its bytes count where a hash proves them.
#include "soulseek_node.h"
#include "slsk_upload.h"

#include "core/chat_manager.h"
#include "core/dao.h"
#include "core/database.h"
#include "core/engine/download.h"
#include "core/engine/engine.h"
#include "core/network_manager.h"
#include "core/rate_limiter.h"
#include "core/search_merge.h"
#include "core/upload_tracker.h"
#include "core/user_manager.h"
#include "engine_fakes.h"

#include "mx/simple_settings.h"
#include "mxhash/ed2k.h"

#include <QtCore/QCborValue>
#include <QtCore/QLoggingCategory>
#include <QtSql/QSqlDatabase>
#include <QtSql/QSqlQuery>
#include <QtTest/QSignalSpy>

using namespace slsktest;
using namespace mx;
namespace k = mx::keys;

namespace {
const QString kName = QStringLiteral("Big Buck Bunny 720p.mkv");

mx::SearchSource source(const QString &user, bool candidate = false)
{
    mx::SearchSource s;
    s.net = s.user.net = Net::Soulseek;
    s.user.id = s.user.name = user;
    s.extra.insert(QStringLiteral("path"), QStringLiteral("OctoMX\\Films\\") + kName);
    if (candidate) s.extra.insert(QStringLiteral("candidate"), true);
    return s;
}

// [wine-2] the core limiter with a download limit, counting how often a download asks it
class DownAskCountingLimiter : public gnuttest::CountingLimiter {
public:
    explicit DownAskCountingLimiter(int downBps) { core.setLimitLan(true); core.setLimits(downBps, 0); }
    qint64 acquireFor(Dir d, Net net, qint64 bytes) override
    {
        if (d != Down) return bytes;
        ++downAsks;
        return core.acquireFor(d, net, bytes);
    }
    void accountTraffic(Dir d, Net net, qint64 wire, qint64 payload) override
    {
        gnuttest::CountingLimiter::accountTraffic(d, net, wire, payload);
        if (d == Down) core.accountTraffic(d, net, wire, payload);
    }
    int limitBps(Dir d) const override { return d == Down ? core.limitBps(d) : 0; }
    qint64 downAsks = 0;
private:
    CoreRateLimiter core{nullptr};
};

struct Engine {
    QString root;
    SimpleSettings settings;
    Database db;
    std::unique_ptr<UploadTracker> uploads;
    std::unique_ptr<DownloadEngine> engine;
    int retryMs = 300;
    explicit Engine(const QString &name)
    {
        root = QDir::fromNativeSeparators(QCoreApplication::applicationDirPath()) + QStringLiteral("/soulseek-test-data/engine-") + name;
        QDir(root).removeRecursively();
        QDir().mkpath(root);
        settings.setValue(QString(k::transfers::IncomingDir), root + QStringLiteral("/incoming"));
        settings.setValue(QString(k::transfers::IncompleteDir), root + QStringLiteral("/incomplete"));
        settings.setValue(QString(k::transfers::MinFreeSpaceMB), 0);
        QString err;
        if (!db.open(root + QStringLiteral("/octomx.db"), &err)) qFatal("%s", qPrintable(err));
        uploads = std::make_unique<UploadTracker>(&settings);
    }
    void up(const QList<NetworkPlugin *> &plugins, int patienceMs = 600000, int refetchBps = 100000, TorrentBackend *torrents = nullptr)
    {
        EngineContext ctx;
        ctx.settings = &settings;
        ctx.db = &db;
        ctx.uploads = uploads.get();
        ctx.plugins = plugins;
        ctx.torrents = torrents;
        ctx.profileDir = root;
        engine = std::make_unique<DownloadEngine>(ctx);
        engine::Tuning t;
        t.sourceRetryBaseMs = retryMs;
        t.persistIntervalMs = 200;
        t.findSourcesBaseMs = 60000;
        t.copyPatienceMs = patienceMs;
        t.copyRefetchBps = refetchBps;
        engine->setTuning(t);
        engine->start();
    }
    void down()
    {
        engine->shutdown();
        engine.reset();
        QCoreApplication::processEvents();
    }
    ~Engine() { if (engine) down(); uploads.reset(); db.close(); }
    QByteArray result(const QString &id) const
    {
        QFile f(engine->transfer(id).savePath);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    QString status(const QString &id, const QString &user) const
    {
        for (const TransferSource &s : engine->transfer(id).sources) if (s.user.id == user) return s.statusText;
        return QString();
    }
};

DownloadRequest request(qint64 size, const QList<SearchSource> &src, const FileHashes &h = FileHashes())
{
    DownloadRequest r;
    r.name = kName;
    r.size = size;
    r.sources = src;
    r.hashes = h;
    return r;
}
}

class TestSoulseekEngine : public QObject {
    Q_OBJECT
    bool webAtEnd = false;   // oneCopyThroughEverything: the web link always back at the end
private slots:
    void initTestCase()
    {
        registerMetaTypes();
        // what goes to the trash here stays in the test's folder
        const QString os = QDir::fromNativeSeparators(QCoreApplication::applicationDirPath()) + QStringLiteral("/soulseek-test-data/engine-os-root");
        QDir(os).removeRecursively();
        qputenv("MX_OS_ROOT", os.toUtf8());
    }

    // [wine-2] a limited download reads in steps of the pump (50 ms) and keeps the limit: a readyRead while the pump
    // waits reads nothing on its own (that read the few bytes refilled meanwhile, thousands of times a second)
    void aLimitedDownloadReadsInSteps()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const int limit = 400 * 1024;
        DownAskCountingLimiter lim(limit);
        a.plugin.init(gnuttest::makeContext(&a.settings, &a.library, &lim, a.dir));
        const QByteArray data = gnuttest::makeTestData(8000000, 3);
        b.addFile(QStringLiteral("Films/") + kName, data);
        b.share();
        QVERIFY(a.up() && b.up());
        gnuttest::MemDownloader d(data.size());
        mx::RangeSource *src = a.plugin.openSource(QStringLiteral("d"), {}, data.size(), source(QStringLiteral("bob")));
        QVERIFY(src);
        d.addSource(src);
        QVERIFY(QTest::qWaitFor([&] { return d.received() > 0; }, 15000));
        QTest::qWait(1500);   // the first burst is spent
        const qint64 asks0 = lim.downAsks, got0 = d.received();
        QElapsedTimer t;
        t.start();
        QTest::qWait(4000);
        const qint64 ms = qMax<qint64>(1, t.elapsed());
        const double rate = double(d.received() - got0) * 1000 / double(ms);
        const qint64 asks = (lim.downAsks - asks0) * 1000 / ms;
        qInfo("soulseek download limited to %d B/s: %.0f B/s (%.1f %%), %lld asks of the limiter a second", limit, rate, rate * 100 / limit, asks);
        QVERIFY2(rate > limit * 0.8 && rate < limit * 1.12, qPrintable(QString::number(rate)));
        QVERIFY2(asks < 150, qPrintable(QString::number(asks)));
        delete src;
    }

    // Three users offer a file of that name and size, each another one inside. The result is exactly
    // one of them.
    void neverMixedFromTwoUsers()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv), c(QStringLiteral("carol"), srv), d(QStringLiteral("dave"), srv);
        const qint64 size = 6000000;
        const QList<QByteArray> data = {gnuttest::makeTestData(size, 1), gnuttest::makeTestData(size, 2), gnuttest::makeTestData(size, 3)};
        b.addFile(QStringLiteral("Films/") + kName, data[0]);
        c.addFile(QStringLiteral("Films/") + kName, data[1]);
        d.addFile(QStringLiteral("Films/") + kName, data[2]);
        for (Node *n : {&b, &c, &d}) n->share();
        QVERIFY(a.up() && b.up() && c.up() && d.up());
        Engine e(QStringLiteral("mix"));
        e.up({&a.plugin});
        // as the search list gives them: the first plain, the others matched by name and size
        const QString id = e.engine->download(request(size, {source(QStringLiteral("bob")), source(QStringLiteral("carol"), true), source(QStringLiteral("dave"), true)}));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 30000));
        QVERIFY(data.contains(e.result(id)));
        int served = 0;
        for (Node *n : {&b, &c, &d}) if (n->library.bytesRead() > 0) ++served;
        QCOMPARE(served, 1);
    }

    // The one user goes away in the middle: the others do not continue that file. Is he away for long,
    // another copy is taken from the start.
    void anotherUserStartsFromTheBeginning_data()
    {
        QTest::addColumn<bool>("patient");
        QTest::newRow("he comes back") << true;
        QTest::newRow("he stays away") << false;
    }
    void anotherUserStartsFromTheBeginning()
    {
        QFETCH(bool, patient);
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv), c(QStringLiteral("carol"), srv);
        const qint64 size = 40000000;
        const QByteArray one = gnuttest::makeTestData(size, 1), two = gnuttest::makeTestData(size, 2);
        b.addFile(QStringLiteral("Films/") + kName, one);
        c.addFile(QStringLiteral("Films/") + kName, two);
        b.share();
        c.share();
        QVERIFY(a.up() && b.up());
        Engine e(QStringLiteral("switch"));
        e.settings.setValue(QString(k::transfers::AutoRetry), true);
        e.up({&a.plugin}, patient ? 600000 : 500, 1000000000);
        const QString id = e.engine->download(request(size, {source(QStringLiteral("bob")), source(QStringLiteral("carol"), true)}));   // carol is offline now
        QVERIFY(QTest::qWaitFor([&] { return b.plugin.uploads()->running() == 1 && b.library.bytesRead() > 100000; }, 15000));
        b.plugin.stop();
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).sourcesActive == 0; }, 10000));
        const qint64 held = e.engine->transfer(id).done;
        QVERIFY(held < size);
        QVERIFY(c.up());
        if (patient) {
            QTest::qWait(1500);
            QCOMPARE(c.library.bytesRead(), qint64(0));
            QVERIFY2(e.status(id, QStringLiteral("carol")).contains(QLatin1String("one user")), qPrintable(e.status(id, QStringLiteral("carol"))));
            QVERIFY(b.up());   // it goes on there
        }
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 60000));
        QVERIFY(e.result(id) == (patient ? one : two));
    }

    // It continues with the same user after a restart of the program.
    void continuesAfterARestart()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv), c(QStringLiteral("carol"), srv);
        const qint64 size = 30000000;
        const QByteArray one = gnuttest::makeTestData(size, 1), two = gnuttest::makeTestData(size, 2);
        b.addFile(QStringLiteral("Films/") + kName, one);
        c.addFile(QStringLiteral("Films/") + kName, two);
        b.share();
        c.share();
        QVERIFY(a.up() && b.up());
        Engine e(QStringLiteral("restart"));
        e.up({&a.plugin});
        const QString id = e.engine->download(request(size, {source(QStringLiteral("bob")), source(QStringLiteral("carol"), true)}));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 3000000; }, 15000));
        e.down();
        QVERIFY(c.up());   // the other user is there now, and first in line
        const qint64 before = b.library.bytesRead();
        e.up({&a.plugin});
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 40000));
        QCOMPARE(e.result(id), one);
        QCOMPARE(c.library.bytesRead(), qint64(0));
        QVERIFY2(b.library.bytesRead() - before < size, qPrintable(QString::number(b.library.bytesRead() - before)));   // not from the start
    }

    // With a hash known and an eD2k source at work a Soulseek copy helps, checked part by part; a
    // different file of that name and size never gets into the result.
    void helpsWhereHashesProveIt_data()
    {
        QTest::addColumn<bool>("same");
        QTest::addColumn<int>("bobBps");   // 0: as fast as this machine
        QTest::newRow("the same file") << true << 0;
        // (the test Macs: Soulseek about 2 MB/s, and eD2k sent bytes held already, again and again)
        QTest::newRow("the same file, a slow user") << true << 1500000;
        QTest::newRow("another file") << false << 0;
    }
    void helpsWhereHashesProveIt()
    {
        QFETCH(bool, same);
        QFETCH(int, bobBps);
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const qint64 size = 40000000;
        const QByteArray data = gnuttest::makeTestData(size, 1);
        b.addFile(QStringLiteral("Films/") + kName, same ? data : gnuttest::makeTestData(size, 2));
        b.share();
        b.limiter.upBps = bobBps;
        QVERIFY(a.up() && b.up());
        etest::TestPlugin ed2k(Net::ED2K, NetworkPlugin::CanFetchRanges);
        ed2k.start();
        hash::Ed2kHasher hasher;
        hasher.update(data);
        FileHashes h;
        h.ed2k = hasher.finish();
        etest::SourceConfig cfg;
        cfg.data = data;
        cfg.bytesPerSec = 5000000;
        cfg.hashSet = hasher.partHashes();
        SearchSource ed = ed2k.addSource(QStringLiteral("test-ed2k://x"), cfg, QStringLiteral("eve"));
        Engine e(same ? QStringLiteral("help") : QStringLiteral("other"));
        e.up({&a.plugin, &ed2k});
        const QString id = e.engine->download(request(size, {ed, source(QStringLiteral("bob"), true)}, h));
        QElapsedTimer took;
        took.start();
        qint64 firstMs = -1;   // when Soulseek sent its first byte
        QTimer probe;
        connect(&probe, &QTimer::timeout, this, [&] { if (firstMs < 0 && b.library.bytesRead() > 0) firstMs = took.elapsed(); });
        probe.start(20);
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 60000));
        QVERIFY(e.result(id) == data);
        const QString told = QStringLiteral("from Soulseek %1, from eD2k %2, Soulseek's first byte after %3 ms, done after %4 ms")
                                 .arg(b.library.bytesRead()).arg(ed2k.served(QStringLiteral("test-ed2k://x"))).arg(firstMs).arg(took.elapsed());
        qInfo().noquote() << told;
        QVERIFY2(b.library.bytesRead() > 0, qPrintable(told));
        if (same) QVERIFY2(ed2k.served(QStringLiteral("test-ed2k://x")) < size * 9 / 10, qPrintable(told));
        // what both networks sent: the file, and little more (nothing fetched twice)
        if (same) QVERIFY2(ed2k.served(QStringLiteral("test-ed2k://x")) + b.library.bytesRead() < size * 5 / 4, qPrintable(told));
        else QVERIFY2(b.library.bytesRead() < size / 2 + 12000000, qPrintable(told));   // the waste of one wrong copy
    }

    // A player waiting for bytes in the run ahead of a slow Soulseek user gets them from eD2k at once: the run is left
    // to that user only for bytes nobody waits for (reviewer's case T: 4.6 to 5.4 s instead of 0.3 s)
    void aPlayerDoesNotWaitForTheSlowUser()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const qint64 size = 40000000;
        const QByteArray data = gnuttest::makeTestData(size, 1);
        b.addFile(QStringLiteral("Films/") + kName, data);
        b.share();
        b.limiter.upBps = 1000000;
        QVERIFY(a.up() && b.up());
        etest::TestPlugin ed2k(Net::ED2K, NetworkPlugin::CanFetchRanges);
        ed2k.start();
        hash::Ed2kHasher hasher;
        hasher.update(data);
        FileHashes h;
        h.ed2k = hasher.finish();
        etest::SourceConfig cfg;
        cfg.data = data;
        cfg.bytesPerSec = 5000000;
        cfg.hashSet = hasher.partHashes();
        SearchSource ed = ed2k.addSource(QStringLiteral("test-ed2k://x"), cfg, QStringLiteral("eve"));
        Engine e(QStringLiteral("player"));
        e.up({&a.plugin, &ed2k});
        const QString id = e.engine->download(request(size, {ed, source(QStringLiteral("bob"), true)}, h));
        QVERIFY(QTest::qWaitFor([&] { return b.library.bytesRead() > 0; }, 30000));
        engine::Download *d = e.engine->downloadObject(id);
        QVERIFY(d);
        constexpr qint64 at = 30000000, urgent = 512 * 1024;   // ahead of the user (he starts near 19.5 MB)
        QCOMPARE(d->streamServable(at).avail, qint64(0));
        d->setStream(true, false, 0);
        engine::Download::StreamRead r;
        r.pos = at;
        r.urgentEnd = at + urgent;
        r.end = at + 4 * urgent;
        r.waiting = true;
        d->setStreamReads({r});
        QElapsedTimer took;
        took.start();
        QVERIFY(QTest::qWaitFor([&] { return d->streamServable(at).avail >= urgent; }, 30000));
        const qint64 ms = took.elapsed();
        qInfo().noquote() << QStringLiteral("the player's bytes after %1 ms").arg(ms);
        QVERIFY2(ms < 2000, qPrintable(QStringLiteral("the player waited %1 ms").arg(ms)));
        d->setStream(false, false, 0);
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 60000));
        QVERIFY(e.result(id) == data);
    }

    // A torrent nobody seeds is filled by a Soulseek user, in one go and checked piece by piece; while the
    // swarm has peers no Soulseek user is bothered.
    void torrents_data()
    {
        QTest::addColumn<bool>("swarm");
        QTest::newRow("nobody in the swarm") << false;
        QTest::newRow("the swarm has peers") << true;
    }
    void torrents()
    {
        QFETCH(bool, swarm);
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const QByteArray data = gnuttest::makeTestData(24 * 1024 * 1024 + 99, 5);
        b.addFile(QStringLiteral("Films/") + kName, data);
        b.share();
        QVERIFY(a.up() && b.up());
        etest::FakeTorrentBackend be;
        const QString tid = be.makeTorrent(kName, {{kName, data}}, 256 * 1024);
        if (swarm) {
            be.known[tid].peerPiecesPerTick = 8;
            be.known[tid].peers = 5;
        }
        Engine e(swarm ? QStringLiteral("torrent-swarm") : QStringLiteral("torrent"));
        e.up({&a.plugin}, 600000, 100000, &be);
        FileHashes h;
        h.btih = QByteArray::fromHex(tid.toLatin1());
        DownloadRequest r = request(data.size(), {source(QStringLiteral("bob"), true)}, h);
        r.uri = QStringLiteral("magnet:?xt=urn:btih:%1").arg(tid);
        int uploads = 0;
        connect(&b.plugin, &NetworkPlugin::uploadFinished, this, [&](const QString &) { ++uploads; });
        const QString id = e.engine->download(r);
        QVERIFY2(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 60000), qPrintable(e.engine->transfer(id).statusText));
        QVERIFY(e.result(id) == data);
        qInfo() << "from Soulseek:" << b.library.bytesRead() << "in" << uploads << "uploads";
        if (swarm) QCOMPARE(b.library.bytesRead(), qint64(0));
        else QVERIFY(b.library.bytesRead() < data.size() * 5 / 4 && uploads <= 2);
    }

    // What was sent counts in the Uploaded / Ratio columns (by the file's hashes), once, also when the other
    // side leaves in the middle
    void uploadsAreCounted()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const qint64 size = 20000000;
        b.addFile(QStringLiteral("Films/") + kName, gnuttest::makeTestData(size, 1));
        b.share();
        QVERIFY(a.up() && b.up());
        QTRY_VERIFY(srv.users[QStringLiteral("bob")].port != 0);
        SimpleSettings settings;
        UploadTracker tracker(&settings);
        tracker.attach(&b.plugin);
        qint64 sum = 0;
        FileHashes of;
        QObject here;
        connect(&tracker, &UploadTracker::bytesSent, &here, [&](const FileHashes &h, qint64 n) { sum += n; of = h; });
        {
            gnuttest::MemDownloader d(size);
            std::unique_ptr<RangeSource> src(a.plugin.openSource(QStringLiteral("d"), {}, size, source(QStringLiteral("bob"))));
            d.addSource(src.get());
            QVERIFY(QTest::qWaitFor([&] { return d.done(); }, 20000));
        }
        QTRY_COMPARE_WITH_TIMEOUT(sum, size, 8000);
        QCOMPARE(of.sha1, b.library.sharedFiles().first().hashes.sha1);
        QCOMPARE(tracker.uploads().size(), 1);
        QCOMPARE(tracker.uploads().first().networks, QList<Net>{Net::Soulseek});
        QTRY_COMPARE(tracker.uploads().first().statusText, transferStateText(TransferState::Completed));
        // gone in the middle
        sum = 0;
        {
            gnuttest::MemDownloader d(size);
            std::unique_ptr<RangeSource> src(a.plugin.openSource(QStringLiteral("d"), {}, size, source(QStringLiteral("bob"))));
            d.addSource(src.get());
            QVERIFY(QTest::qWaitFor([&] { return d.received() > 1000000; }, 20000));
            src->close();
        }
        QTRY_COMPARE_WITH_TIMEOUT(tracker.activeCount(), 0, 8000);
        QVERIFY2(sum > 0 && sum < size, qPrintable(QString::number(sum)));
    }

    // "Download to" another folder, as for the other networks
    void intoAChosenFolder()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const QByteArray data = gnuttest::makeTestData(3000000, 1);
        b.addFile(QStringLiteral("Films/") + kName, data);
        b.share();
        QVERIFY(a.up() && b.up());
        Engine e(QStringLiteral("folder"));
        e.up({&a.plugin});
        DownloadRequest r = request(data.size(), {source(QStringLiteral("bob"))});
        r.saveDir = e.root + QStringLiteral("/other folder");
        const QString id = e.engine->download(r);
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 20000));
        QVERIFY(e.result(id) == data);
        QCOMPARE(QFileInfo(e.engine->transfer(id).savePath).absolutePath(), QFileInfo(r.saveDir).absoluteFilePath());
    }

    // No line of the log, at any level, names a user: not us, not the others (the log goes into problem reports)
    void nobodyIsNamedInTheLog()
    {
        static QStringList lines;
        lines.clear();
        static QtMessageHandler before = nullptr;
        before = qInstallMessageHandler([](QtMsgType t, const QMessageLogContext &c, const QString &m) {
            if (c.category && QByteArray(c.category).startsWith("mx.")) lines << m;
            if (before) before(t, c, m);
        });
        struct Restore { ~Restore() { qInstallMessageHandler(before); } } restore;
        QLoggingCategory::setFilterRules(QStringLiteral("mx.*.debug=true"));
        FakeServer srv;
        QVERIFY(srv.start());
        const QString me = QStringLiteral("zebraone"), him = QStringLiteral("zebratwo"), gone = QStringLiteral("zebrathree");
        {
            Node a(me, srv), b(him, srv);
            SimpleSettings settings;
            UploadTracker tracker(&settings);
            tracker.attach(&b.plugin);
            QObject here;
            for (Node *n : {&a, &b})
                connect(&n->plugin, &NetworkPlugin::logMessage, &here, [](const QString &t) { lines << t; });   // the core logs these
            const qint64 size = 30000000;
            b.addFile(QStringLiteral("Films/") + kName, gnuttest::makeTestData(size, 1));
            b.share();
            QVERIFY(a.up() && b.up());
            Engine e(QStringLiteral("names"));
            e.up({&a.plugin});
            SearchSource third = source(gone, true);   // offline
            const QString id = e.engine->download(request(size, {third, source(him)}));
            QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 2000000; }, 20000));
            e.down();
            e.up({&a.plugin});
            QTest::qWait(500);
            for (const TransferSource &s : e.engine->transfer(id).sources) if (s.user.id == gone) e.engine->cancelSource(id, s.id);   // removed by the user
            // somebody who only says he is the other one, and a search
            QTcpSocket x;
            x.bind(QHostAddress(QStringLiteral("127.0.0.2")), 0);
            x.connectToHost(QHostAddress::LocalHost, a.plugin.port());
            if (x.waitForConnected(1000)) {
                x.write(frame8(1, Writer().str(him).str(QStringLiteral("P")).u32(0).d) + frame32(peer::UserInfoRequest) + frame8(9, "x"));
                QTest::qWait(300);
            }
            QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 30000));
            srv.users[me].sock->abort();
            QTest::qWait(300);
        }
        // lines that tell which source they are about were among them
        QVERIFY2(!lines.filter(QStringLiteral("9|")).isEmpty(), qPrintable(lines.join(QLatin1Char('\n'))));
        for (const QString &l : std::as_const(lines))
            QVERIFY2(!l.contains(QLatin1String("zebra"), Qt::CaseInsensitive), qPrintable(l));
    }

    // Private messages to and from Soulseek users in the one chat service; the Networks page's state.
    void privateMessagesAndState()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node b(QStringLiteral("bob"), srv);
        QVERIFY(b.up());
        SimpleSettings settings;
        settings.setValue(QString(k::soulseek::Server), srv.address());
        settings.setValue(QString(k::soulseek::Port), 0);
        QVERIFY(settings.b(k::soulseek::Enabled));   // on, but off until there is an account
        NetworkManager net(&settings, {createSoulseekPlugin()});
        net.initPlugins(b.dir + QStringLiteral("/core"), nullptr, nullptr);
        UserManager users(&settings, &net, nullptr);
        ChatManager chat(&settings, &net, &users, nullptr);
        chat.start();
        net.startNetworks(true);
        QCOMPARE(net.status(Net::Soulseek).state, ConnState::Disabled);
        QCOMPARE(net.summary().networksEnabled, 0);
        settings.setValue(QString(k::soulseek::UserName), QStringLiteral("alice"));
        settings.setValue(QString(k::soulseek::Password), QStringLiteral("pw"));
        // the Log In button
        settings.setValue(QString(k::soulseek::Confirmed), soulseekAccountMark(QStringLiteral("alice"), QStringLiteral("pw"), srv.address()));
        net.disconnectNetwork(Net::Soulseek);
        net.connectNetwork(Net::Soulseek);
        QVERIFY(QTest::qWaitFor([&] { return net.status(Net::Soulseek).state == ConnState::Connected; }, 8000));
        QCOMPARE(net.summary().primary, 1);

        QList<ChatMessage> shown, other;
        connect(&chat, &ChatService::messageReceived, this, [&](const ChatMessage &m) { shown << m; });
        connect(qobject_cast<ChatEvents *>(b.plugin.chatEvents()), &ChatEvents::messageReceived, this, [&](const ChatMessage &m) { other << m; });
        UserRef bob;
        bob.net = Net::Soulseek;
        bob.id = bob.name = QStringLiteral("bob");
        chat.sendPrivateMessage(bob, QStringLiteral("hello"));
        QCOMPARE(shown.size(), 1);   // our own line
        QCOMPARE(shown.first().from.id, QStringLiteral("alice"));
        QVERIFY(QTest::qWaitFor([&] { return other.size() == 1; }, 5000));
        UserRef alice = other.first().from;
        b.plugin.sendPrivateMessage(alice, QStringLiteral("hi back"));
        QVERIFY(QTest::qWaitFor([&] { return shown.size() == 2; }, 5000));
        QCOMPARE(shown.last().text, QStringLiteral("hi back"));
        QCOMPARE(shown.last().kind, ChatKind::Private);
        users.ignore(bob, true);     // an ignored user's lines are not shown
        b.plugin.sendPrivateMessage(alice, QStringLiteral("again"));
        QTRY_COMPARE(srv.acked.size(), 3);
        QCOMPARE(shown.size(), 2);
        // "Enable Soulseek": off logs out and nothing is sent, on logs in again
        settings.setValue(QString(k::soulseek::Enabled), false);
        QTRY_VERIFY(!srv.users.contains(QStringLiteral("alice")));
        QVERIFY(!net.isRunning(Net::Soulseek));
        chat.sendPrivateMessage(bob, QStringLiteral("anybody?"));
        QCOMPARE(shown.last().kind, ChatKind::Error);
        settings.setValue(QString(k::soulseek::Enabled), true);
        QTRY_VERIFY(srv.users.contains(QStringLiteral("alice")));
    }

    // review 13: the same user offers a second file of that name and size: a source that is at work keeps
    // the file it began with
    void aSourceKeepsItsFile()
    {
        struct Plugin : etest::TestPlugin {
            using TestPlugin::TestPlugin;
            QStringList opened;
            RangeSource *openSource(const QString &id, const FileHashes &h, qint64 size, const SearchSource &src) override
            {
                opened << src.extra.value(QStringLiteral("path")).toString();
                return TestPlugin::openSource(id, h, size, src);
            }
        } slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges);
        slsk.start();
        etest::SourceConfig cfg;
        cfg.data = gnuttest::makeTestData(8000000, 1);
        cfg.stallAfterBytes = true;   // it stops in the middle
        cfg.stallAt = 1000000;
        SearchSource one = slsk.addSource(QStringLiteral("test-slsk://x"), cfg, QStringLiteral("bob"));
        one.extra.insert(QStringLiteral("path"), QStringLiteral("A\\x.mkv"));
        Engine e(QStringLiteral("path"));
        e.up({&slsk});
        const QString id = e.engine->download(request(cfg.data.size(), {one}));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).sourcesActive == 1; }, 5000));
        SearchSource two = one;
        two.extra.insert(QStringLiteral("path"), QStringLiteral("B\\x.mkv"));
        two.extra.insert(QStringLiteral("latin1"), true);
        slsk.emitSources(id, {two});
        QTest::qWait(300);
        e.engine->pause(id);   // and while it is closed, with a part of the file held
        slsk.emitSources(id, {two});
        QTest::qWait(300);
        e.engine->resume(id);
        QVERIFY(QTest::qWaitFor([&] { return slsk.opened.size() >= 2; }, 20000));
        for (const QString &p : std::as_const(slsk.opened)) QCOMPARE(p, QStringLiteral("A\\x.mkv"));
    }

    // third review, H, the order that was reported: path A waits with nothing held, paused, path B is found, resumed,
    // a part comes from B; after a restart it goes on with B. And a record that says "from several" starts over.
    void theNewPathSurvivesARestart()
    {
        struct Plugin : etest::TestPlugin {
            using TestPlugin::TestPlugin;
            QStringList opened;
            RangeSource *openSource(const QString &id, const FileHashes &h, qint64 size, const SearchSource &src) override
            {
                opened << src.extra.value(QStringLiteral("path")).toString();
                SearchSource s = src;
                s.uri = opened.last().startsWith(QLatin1Char('A')) ? QStringLiteral("test-slsk://a") : QStringLiteral("test-slsk://b");
                return TestPlugin::openSource(id, h, size, s);
            }
        } slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges);
        slsk.start();
        etest::SourceConfig a, b;
        a.data = gnuttest::makeTestData(4000000, 1);
        a.queuedMs = 60000;
        b.data = gnuttest::makeTestData(4000000, 2);
        b.bytesPerSec = 1000000;
        b.maxPending = 1;
        slsk.addSource(QStringLiteral("test-slsk://a"), a);
        slsk.addSource(QStringLiteral("test-slsk://b"), b);
        SearchSource one = source(QStringLiteral("bob")), two = one;
        one.extra.insert(QStringLiteral("path"), QStringLiteral("A\\x.mkv"));
        two.extra.insert(QStringLiteral("path"), QStringLiteral("B\\x.mkv"));
        Engine e(QStringLiteral("newpath"));
        e.up({&slsk});
        const QString id = e.engine->download(request(a.data.size(), {one}));
        QVERIFY(QTest::qWaitFor([&] { return slsk.opened.size() == 1; }, 5000));
        e.engine->pause(id);
        slsk.emitSources(id, {two});
        e.engine->resume(id);
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 1000000; }, 10000));
        e.down();
        slsk.opened.clear();
        e.up({&slsk});
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 1500000; }, 10000));
        QCOMPARE(slsk.opened.value(0), QStringLiteral("B\\x.mkv"));
        e.down();
        DownloadsDao dao(&e.db);
        DownloadRecord r;
        QVERIFY(dao.get(id, &r));
        QVariantMap m = QCborValue::fromCbor(r.engineState).toVariant().toMap();
        const QString part = m.value(QStringLiteral("partPath")).toString();
        QFile f(part);
        QVERIFY(f.open(QIODevice::ReadWrite));
        f.write(a.data.left(200000));
        f.close();
        m.insert(QStringLiteral("copyMixed"), true);
        r.engineState = QCborValue::fromVariant(m).toCbor();
        QVERIFY(dao.upsert(r));
        e.up({&slsk});
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 30000));
        QVERIFY(e.result(id) == b.data);
        QVERIFY(!QFile::exists(part));
    }

    // fourth review, K: the list says the whole file is there, the part file is gone (deleted while OctoMX was closed, or
    // an older list after a power cut). Nothing is finished from what is not on the disk, and the file comes again,
    // under a name that never held another copy.
    void aRecordThatClaimsTooMuch()
    {
        etest::TestPlugin slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges);
        slsk.start();
        etest::SourceConfig c;
        c.data = gnuttest::makeTestData(3000000, 4);
        c.bytesPerSec = 1500000;
        SearchSource one = slsk.addSource(QStringLiteral("test-slsk://x"), c, QStringLiteral("bob"));
        one.extra.insert(QStringLiteral("path"), QStringLiteral("A\\x.mkv"));
        Engine e(QStringLiteral("claims"));
        e.up({&slsk});
        const QString id = e.engine->download(request(c.data.size(), {one}));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 500000; }, 10000));
        e.down();
        DownloadsDao dao(&e.db);
        DownloadRecord r;
        QVERIFY(dao.get(id, &r));
        QVariantMap m = QCborValue::fromCbor(r.engineState).toVariant().toMap();
        const QString part = m.value(QStringLiteral("partPath")).toString();
        QVERIFY(QFile::remove(part));
        m.insert(QStringLiteral("held"), QVariantList{QVariantList{0, c.data.size()}});
        r.engineState = QCborValue::fromVariant(m).toCbor();
        r.done = c.data.size();
        QVERIFY(dao.upsert(r));
        e.up({&slsk});
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 20000));
        QVERIFY(e.result(id) == c.data);
        QVERIFY(slsk.served(QStringLiteral("test-slsk://x")) >= c.data.size());
    }

    // fourth review, N: removed with "keep the file", then a power cut brings an older list back that still has the
    // download. It is in the list once, its kept part file is not cleaned away, and it goes on from it.
    void keptAndInTheListAgain()
    {
        etest::TestPlugin slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges);
        slsk.start();
        etest::SourceConfig c;
        c.data = gnuttest::makeTestData(3000000, 5);
        c.bytesPerSec = 1500000;
        SearchSource one = slsk.addSource(QStringLiteral("test-slsk://x"), c, QStringLiteral("bob"));
        one.extra.insert(QStringLiteral("path"), QStringLiteral("A\\x.mkv"));
        Engine e(QStringLiteral("keptlist"));
        e.up({&slsk});
        const QString id = e.engine->download(request(c.data.size(), {one}));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 300000; }, 10000));
        e.db.flush();
        DownloadsDao dao(&e.db);
        DownloadRecord before;
        QVERIFY(dao.get(id, &before));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 1200000; }, 10000));
        e.engine->removeDownload(id, FileRemoval::Keep);
        QTest::qWait(100);
        e.down();
        QStringList kept;
        for (const QString &f : QDir(e.root + QStringLiteral("/incomplete")).entryList({QStringLiteral("*.part")}, QDir::Files)) kept << f;
        QCOMPARE(kept.size(), 1);
        QVERIFY(dao.upsert(before));   // the power cut
        QVERIFY(dao.addSources(id, {one}));
        e.db.flush();
        e.up({&slsk});
        QCOMPARE(e.engine->downloads().size(), 1);
        for (const PartialFile &p : e.engine->partialFiles()) QVERIFY2(!p.kept, qPrintable(p.path));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 20000));
        QVERIFY(e.result(id) == c.data);
        QVERIFY(slsk.served(QStringLiteral("test-slsk://x")) < c.data.size() + 600000);   // it went on from the kept part
    }

    // fifth review, R and S: after a power cut one download has two files, the list's and a kept one. The start cleanup
    // leaves the kept one alone (keptPart), also after the kept one is taken up again under a new id, while its file
    // still has the old id's name (partInList). Both finish with the right data.
    void twoFilesOfOneDownload()
    {
        etest::TestPlugin slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges);
        slsk.start();
        etest::SourceConfig c;
        c.data = gnuttest::makeTestData(3000000, 31);
        c.bytesPerSec = 1000000;
        SearchSource one = slsk.addSource(QStringLiteral("test-slsk://x"), c, QStringLiteral("bob"));
        one.extra.insert(QStringLiteral("path"), QStringLiteral("A\\x.mkv"));
        Engine e(QStringLiteral("twofiles"));
        e.up({&slsk});
        const QDir dir(e.root + QStringLiteral("/incomplete"));
        const auto parts = [&] { return dir.entryList({QStringLiteral("*.part")}, QDir::Files); };
        const QString x = e.engine->download(request(c.data.size(), {one}));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(x).done > 500000; }, 10000));
        e.engine->pause(x);
        e.down();   // (a record that claims what the file holds)
        DownloadsDao dao(&e.db);
        DownloadRecord before;
        QVERIFY(dao.get(x, &before));
        e.up({&slsk});
        QCOMPARE(parts().size(), 1);
        const QString first = parts().first();
        const QString aside = e.root + QStringLiteral("/aside.bin");
        QVERIFY(QFile::copy(dir.filePath(first), aside));
        e.engine->restartDownload(x);
        e.engine->resume(x);
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(x).done > 500000; }, 10000));
        e.engine->removeDownload(x, FileRemoval::Keep);
        QTest::qWait(200);
        e.down();
        QCOMPARE(parts().size(), 1);
        const QString keptFile = parts().first();
        QVERIFY(keptFile != first);
        // the power cut: the older list, and its file as it was
        QVERIFY(QFile::copy(aside, dir.filePath(first)));
        before.state = int(TransferState::Paused);
        QVERIFY(dao.upsert(before));
        QVERIFY(dao.addSources(x, {one}));
        e.db.flush();
        e.up({&slsk});
        QVERIFY2(QFile::exists(dir.filePath(keptFile)), "the start cleanup took the kept file");
        bool kept = false;
        for (const PartialFile &p : e.engine->partialFiles()) if (p.kept && QFileInfo(p.path).fileName() == keptFile) kept = true;
        QVERIFY(kept);
        // taken up again: in the list under a new id, its file keeps the name
        DownloadRequest again = request(c.data.size(), {one});
        again.startPaused = true;
        const QString y = e.engine->download(again);
        QVERIFY(!y.isEmpty() && y != x);
        e.down();
        e.up({&slsk});
        QVERIFY2(QFile::exists(dir.filePath(keptFile)), "the start cleanup took the file of the download taken up again");
        QVERIFY2(QFile::exists(dir.filePath(first)), "the start cleanup took the list's file");
        e.engine->removeDownload(x, FileRemoval::Delete);   // (both would finish under one name)
        e.engine->resume(y);
        QVERIFY2(QTest::qWaitFor([&] { return e.engine->transfer(y).state == TransferState::Completed; }, 20000),
                 qPrintable(e.engine->transfer(y).statusText));
        QVERIFY(e.result(y) == c.data);
    }

    // fifth review, R: the two orders of the fourth review, K, each its own test. (a) a web link sent half, Restart
    // Download, a Soulseek user sends, power cut; (b) the part file is lost, another user sends, power cut. Each
    // finished file is exactly one copy.
    void theOrdersOfTheFourthReview_data()
    {
        QTest::addColumn<bool>("web");
        QTest::newRow("web half, Restart Download, a user, power cut") << true;
        QTest::newRow("part file lost, another user, power cut") << false;
    }
    void theOrdersOfTheFourthReview()
    {
        QFETCH(bool, web);
        etest::TestPlugin slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges), http(Net::Http, NetworkPlugin::CanFetchRanges);
        slsk.start();
        http.start();
        etest::SourceConfig b, cc, w;
        b.data = gnuttest::makeTestData(3000000, 41);
        cc.data = gnuttest::makeTestData(3000000, 42);
        w.data = gnuttest::makeTestData(3000000, 43);
        b.bytesPerSec = cc.bytesPerSec = w.bytesPerSec = 600000;   // (not finished before the record claims a part)
        const QString bobUri = QStringLiteral("test-slsk://b"), carolUri = QStringLiteral("test-slsk://c"), webUri = QStringLiteral("http://192.0.2.1/x.mkv");
        SearchSource sb = slsk.addSource(bobUri, b, QStringLiteral("bob"));
        SearchSource sc = slsk.addSource(carolUri, cc, QStringLiteral("carol"));
        SearchSource sw = http.addSource(webUri, w);
        sb.extra.insert(QStringLiteral("path"), QStringLiteral("A\\x.mkv"));
        sc.extra.insert(QStringLiteral("path"), QStringLiteral("C\\x.mkv"));
        sc.extra.insert(QStringLiteral("candidate"), true);
        Engine e(web ? QStringLiteral("order-a") : QStringLiteral("order-b"));
        e.up({&slsk, &http}, 150, 1000000000);
        const QString id = e.engine->download(request(b.data.size(), web ? QList<SearchSource>{sw, sb} : QList<SearchSource>{sb}));
        DownloadsDao dao(&e.db);
        DownloadRecord before;
        const auto claims = [](const DownloadRecord &r) {   // what the stored record says the file holds (synced)
            qint64 n = 0;
            for (const QVariant &v : QCborValue::fromCbor(r.engineState).toVariant().toMap().value(QStringLiteral("held")).toList()) {
                const QVariantList p = v.toList();
                if (p.size() == 2) n += p.at(1).toLongLong() - p.at(0).toLongLong();
            }
            return n;
        };
        QVERIFY(QTest::qWaitFor([&] { e.db.flush(); return dao.get(id, &before) && claims(before) > 600000; }, 15000));
        const auto closeAll = [](etest::TestPlugin &p) {
            for (const QPointer<etest::TestSource> &x : QList<QPointer<etest::TestSource>>(p.sources)) if (x) x->close();
        };
        qint64 served = 0;
        if (web) {
            http.configs[webUri].failOpen = true;   // the web link goes away for a while
            closeAll(http);
            served = slsk.served(bobUri);
            e.engine->restartDownload(id);
            QVERIFY2(QTest::qWaitFor([&] { return slsk.served(bobUri) > served + 300000; }, 10000),
                     qPrintable(e.engine->transfer(id).statusText + QLatin1Char(' ') + e.status(id, QStringLiteral("bob"))));
        } else {
            e.down();
            const QDir dir(e.root + QStringLiteral("/incomplete"));
            for (const QString &f : dir.entryList({QStringLiteral("*.part")}, QDir::Files)) QFile::remove(dir.filePath(f));
            slsk.configs[bobUri].failOpen = true;   // bob goes away, carol is there
            e.up({&slsk, &http}, 150, 1000000000);
            slsk.emitSources(id, {sc});
            QVERIFY(QTest::qWaitFor([&] { return slsk.served(carolUri) > 300000; }, 10000));
        }
        // the power cut: the older record, the files as they are
        e.engine.reset();
        e.db.flush();
        QVERIFY(dao.upsert(before));
        QVERIFY(dao.addSources(id, web ? QList<SearchSource>{sw, sb} : QList<SearchSource>{sb}));
        e.db.flush();
        http.configs[webUri].failOpen = false;
        slsk.configs[bobUri].failOpen = false;
        slsk.configs[carolUri].failOpen = true;
        e.up({&slsk, &http}, 150, 1000000000);
        e.engine->resume(id);
        QVERIFY2(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 20000),
                 qPrintable(e.engine->transfer(id).statusText));
        const QByteArray got = e.result(id);
        QVERIFY2(got == b.data || got == cc.data || got == w.data, "a mix of copies");
    }

    // fifth review, R: orders of the matrix that mixed copies without a new part file name
    void oneCopyOrdersThatMixed_data()
    {
        QTest::addColumn<int>("seed");
        for (int i : {59, 75, 79}) QTest::newRow(qPrintable(QString::number(i))) << i;
    }
    void oneCopyOrdersThatMixed()   // (as the review ran them: the web link always back at the end)
    {
        webAtEnd = true;
        oneCopyThroughEverything();
        webAtEnd = false;
    }

    // fifth review, Q: the held part came over one network, its source is gone for good, and only the other network
    // has the file. After the patience another copy starts from the beginning (a web part, only a Soulseek user left;
    // a Soulseek part, only the web link left).
    void theHeldPartsSourceIsGone_data()
    {
        QTest::addColumn<bool>("webFirst");
        QTest::newRow("a web part, only a Soulseek user left") << true;
        QTest::newRow("a Soulseek part, only the web link left") << false;
    }
    void theHeldPartsSourceIsGone()
    {
        QFETCH(bool, webFirst);
        etest::TestPlugin slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges), web(Net::Http, NetworkPlugin::CanFetchRanges);
        slsk.start();
        web.start();
        etest::SourceConfig b, w;
        b.data = gnuttest::makeTestData(3000000, 21);
        w.data = gnuttest::makeTestData(3000000, 22);
        b.bytesPerSec = w.bytesPerSec = 1500000;
        SearchSource sb = slsk.addSource(QStringLiteral("test-slsk://b"), b, QStringLiteral("bob"));
        sb.extra.insert(QStringLiteral("path"), QStringLiteral("A\\x.mkv"));
        sb.extra.insert(QStringLiteral("candidate"), true);
        SearchSource sw = web.addSource(QStringLiteral("http://192.0.2.1/x.mkv"), w);
        Engine e(webFirst ? QStringLiteral("gone-web") : QStringLiteral("gone-slsk"));
        e.up({&slsk, &web}, 150, 1000000000);
        const QString id = e.engine->download(request(b.data.size(), {webFirst ? sw : sb}));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 900000; }, 10000));
        e.engine->pause(id);
        QTest::qWait(100);
        e.down();
        DownloadsDao dao(&e.db);
        QVERIFY(dao.addSources(id, {webFirst ? sb : sw}));   // the other network has it
        e.db.flush();
        if (webFirst) e.up({&slsk}, 150, 1000000000);        // the web link is gone for good
        else {
            slsk.configs[QStringLiteral("test-slsk://b")].failOpen = true;   // bob is gone for good
            e.up({&slsk, &web}, 150, 1000000000);
        }
        e.engine->resume(id);
        QVERIFY2(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 20000),
                 qPrintable(e.engine->transfer(id).statusText));
        QVERIFY(e.result(id) == (webFirst ? b.data : w.data));
    }

    // fourth review, O: a magnet nobody serves, not even its file list, and two Soulseek users have the file. After the
    // time for the file list the download goes on from one of them; a copy on eD2k matched by name and size still waits
    // for something that can check it.
    void aDeadMagnetIsHelped()
    {
        etest::TestPlugin slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges), ed2k(Net::ED2K, NetworkPlugin::CanFetchRanges);
        slsk.start();
        ed2k.start();
        etest::SourceConfig b, c, x;
        b.data = gnuttest::makeTestData(3000000, 6);
        c.data = gnuttest::makeTestData(3000000, 7);
        x.data = gnuttest::makeTestData(3000000, 8);
        b.bytesPerSec = c.bytesPerSec = 1500000;
        SearchSource sb = slsk.addSource(QStringLiteral("test-slsk://b"), b, QStringLiteral("bob"));
        SearchSource sc = slsk.addSource(QStringLiteral("test-slsk://c"), c, QStringLiteral("carol"));
        SearchSource sx = ed2k.addSource(QStringLiteral("test-ed2k://x"), x, QStringLiteral("erin"));
        for (SearchSource *s : {&sb, &sc, &sx}) s->extra.insert(QStringLiteral("candidate"), true);
        sb.extra.insert(QStringLiteral("path"), QStringLiteral("A\\x.mkv"));
        sc.extra.insert(QStringLiteral("path"), QStringLiteral("C\\x.mkv"));
        etest::FakeTorrentBackend be;
        Engine e(QStringLiteral("deadmagnet"));
        e.settings.setValue(QString(k::transfers::MetadataTimeoutSec), 3);
        e.up({&slsk, &ed2k}, 600000, 100000, &be);
        const QString tid = QStringLiteral("0123456789abcdef0123456789abcdef01234567");
        FileHashes h;
        h.btih = QByteArray::fromHex(tid.toLatin1());
        DownloadRequest r = request(b.data.size(), {sb, sc, sx}, h);
        r.uri = QStringLiteral("magnet:?xt=urn:btih:%1").arg(tid);
        const QString id = e.engine->download(r);
        QVERIFY2(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 30000),
                 qPrintable(e.engine->transfer(id).statusText));
        const QByteArray got = e.result(id);
        QVERIFY(got == b.data || got == c.data);
        QCOMPARE(ed2k.served(QStringLiteral("test-ed2k://x")), qint64(0));
    }

    // a part file left by a copy that was given up goes at the next start; the one in use stays, also when the folder
    // of the incomplete files is reached by another name now
    void onlyStalePartsAreRemoved()
    {
        etest::TestPlugin slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges);
        slsk.start();
        etest::SourceConfig c;
        c.data = gnuttest::makeTestData(4000000, 1);
        c.bytesPerSec = 1500000;
        SearchSource one = slsk.addSource(QStringLiteral("test-slsk://x"), c, QStringLiteral("bob"));
        one.extra.insert(QStringLiteral("path"), QStringLiteral("A\\x.mkv"));
        Engine e(QStringLiteral("stale"));
        e.up({&slsk});
        const QString id = e.engine->download(request(c.data.size(), {one}));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 1500000; }, 10000));
        e.down();
        const QString dir = e.root + QStringLiteral("/incomplete"), stale = dir + QLatin1Char('/') + id + QStringLiteral("-0badf00d.part");
        QVERIFY(gnuttest::writeFile(stale, "x"));
        // [freeze-611] the folder is listed once for every download now: the rule of what goes stays the same.
        // Goes: <id>-<8 characters>.part. Stays: every other name, a folder, the part of another download.
        const QString staleUpper = dir + QLatin1Char('/') + id + QStringLiteral("-0BADF00E.part");
        QVERIFY(gnuttest::writeFile(staleUpper, "x"));
        QStringList stay = {id + QStringLiteral("-0badf00.part"), id + QStringLiteral("x.part"), id + QStringLiteral("-0badf00dd.part"),
                            id + QStringLiteral(".part.old"), QStringLiteral("a") + id + QStringLiteral("-0badf00d.part"),
                            QStringLiteral("0123456789abcdef0123456789abcdef-0badf00d.part")};
#ifdef Q_OS_LINUX   // names that differ only in case: one file on the disks of Windows and macOS
        stay << id + QStringLiteral("-0badf00f.PART");
        if (id.toUpper() != id) stay << id.toUpper() + QStringLiteral("-0badf00d.part") << id.toUpper() + QStringLiteral(".part");
#endif
        for (const QString &n : std::as_const(stay)) QVERIFY(gnuttest::writeFile(dir + QLatin1Char('/') + n, "x"));
        const QString aFolder = dir + QLatin1Char('/') + id + QStringLiteral("-0badf0aa.part");
        QVERIFY(QDir().mkpath(aFolder));
        const QString link = e.root + QStringLiteral("/link");
        if (QFile::link(dir, link) && QFileInfo(link).isDir()) e.settings.setValue(QString(k::transfers::IncompleteDir), link);
        e.up({&slsk});
        QVERIFY(!QFile::exists(stale));
        QVERIFY(!QFile::exists(staleUpper));
        for (const QString &n : std::as_const(stay)) QVERIFY2(QFile::exists(dir + QLatin1Char('/') + n), qPrintable(n));
        QVERIFY(QFileInfo(aFolder).isDir());
        QVERIFY(QFile::exists(dir + QLatin1Char('/') + id + QStringLiteral(".part")));
        QVERIFY(e.engine->transfer(id).done > 1000000);
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 20000));
        QVERIFY(e.result(id) == c.data);
    }

    // third and fourth review, H, K, N: every byte of a file without a hash comes from one copy, whatever happens
    // meanwhile. Six different files of one name and size: two of one Soulseek user, two of others, a web link, a copy on
    // eD2k matched by name and size. In random order: pause, resume, restart, Restart Download, crash, a power cut at any
    // step (the list of any earlier step is back, the files are as they are), the part file deleted while OctoMX is
    // closed, another path, users that come and go, removing the download and wanting the file again (its kept part is
    // taken up). Every file that finishes is exactly one of the six.
    void oneCopyThroughEverything_data()
    {
        QTest::addColumn<int>("seed");
        const int from = qMax(1, qEnvironmentVariableIntValue("MX_MATRIX_FROM"));
        for (int i = from; i < from + qMax(8, qEnvironmentVariableIntValue("MX_MATRIX_ROWS")); ++i) QTest::newRow(qPrintable(QString::number(i))) << i;
    }
    void oneCopyThroughEverything()
    {
        QFETCH(int, seed);
        QRandomGenerator g(seed * 7919);
        constexpr qint64 size = 3000000;
        static const QStringList users = {QStringLiteral("bob"), QStringLiteral("bob"), QStringLiteral("carol"), QStringLiteral("dave")};
        static const QStringList paths = {QStringLiteral("A\\x.mkv"), QStringLiteral("B\\x.mkv"), QStringLiteral("C\\x.mkv"), QStringLiteral("D\\x.mkv")};
        struct Plugin : etest::TestPlugin {
            using TestPlugin::TestPlugin;
            QList<QByteArray> data;
            QSet<QString> away;
            RangeSource *openSource(const QString &, const FileHashes &, qint64, const SearchSource &src) override
            {
                const int i = src.net == Net::Http ? 4 : src.net == Net::ED2K ? 5 : int(paths.indexOf(src.extra.value(QStringLiteral("path")).toString()));
                if (i < 0 || away.contains(src.user.id)) return nullptr;
                etest::SourceConfig c;
                c.data = data.at(i);
                c.bytesPerSec = 4000000;
                c.maxPending = 1;
                auto *t = new etest::TestSource(src, c);
                sources << t;
                return t;
            }
        };
        QList<QByteArray> data;
        for (int i = 0; i < 6; ++i) data << gnuttest::makeTestData(size, 100 + i);
        auto src = [&](int i) {
            SearchSource s;
            s.net = s.user.net = i == 4 ? Net::Http : i == 5 ? Net::ED2K : Net::Soulseek;
            if (i == 4) { s.uri = QStringLiteral("http://192.0.2.1/x.mkv"); return s; }
            s.user.id = s.user.name = users.value(i, QStringLiteral("erin"));
            if (i == 5) {
                FileHashes h;
                hash::Ed2kHasher x;
                x.update(data.at(5));
                h.ed2k = x.finish();
                s.extra.insert(QStringLiteral("hashes"), h.toVariant());
            } else {
                s.extra.insert(QStringLiteral("path"), paths.at(i));
            }
            if (i != 0) s.extra.insert(QStringLiteral("candidate"), true);
            return s;
        };
        auto plugin = std::make_unique<Plugin>(Net::Soulseek, NetworkPlugin::CanFetchRanges);
        auto web = std::make_unique<Plugin>(Net::Http, NetworkPlugin::CanFetchRanges);
        auto ed2k = std::make_unique<Plugin>(Net::ED2K, NetworkPlugin::CanFetchRanges);
        Engine e(QStringLiteral("matrix-%1").arg(seed));
        e.retryMs = 20;
        const QList<Plugin *> all = {plugin.get(), web.get(), ed2k.get()};
        for (Plugin *p : all) { p->start(); p->data = data; }
        auto up = [&] { e.up({plugin.get(), web.get(), ed2k.get()}, 150, 1000000000); };   // another copy after 0.15 s already
        auto wanted = [&] {
            QList<SearchSource> l = {src(g.bounded(4)), src(3)};
            if (g.bounded(2)) l.prepend(src(4));
            if (g.bounded(3) == 0) l << src(5);
            return e.engine->download(request(size, l));
        };
        up();
        wanted();
        DownloadsDao dao(&e.db);
        QList<QList<DownloadRecord>> steps;
        QStringList story;
        auto ids = [&] { QStringList l; for (const TransferInfo &t : e.engine->downloads()) l << t.id; return l; };
        auto any = [&] { const QStringList l = ids(); return l.isEmpty() ? wanted() : l.at(g.bounded(int(l.size()))); };
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 4000) {
            e.db.flush();
            steps << dao.all();
            QTest::qWait(g.bounded(20, 260));
            const QString id = any();
            switch (g.bounded(13)) {
            case 0: story << QStringLiteral("pause"); e.engine->pause(id); break;
            case 1: story << QStringLiteral("resume"); e.engine->resume(id); break;
            case 2: story << QStringLiteral("restart"); e.down(); up(); break;
            case 3:   // killed: what the program had queued for the database is there, nothing else is tidied up
                story << QStringLiteral("crash");
                e.engine.reset();
                up();
                break;
            case 4: case 5: {
                const int back = g.bounded(int(steps.size()));
                story << QStringLiteral("power cut to step %1 of %2").arg(back).arg(steps.size());
                e.engine.reset();
                e.db.flush();
                for (const DownloadRecord &r : dao.all()) dao.remove(r.id);
                for (const DownloadRecord &r : steps.at(back)) { dao.upsert(r); dao.addSources(r.id, {src(g.bounded(4)), src(4)}); }
                e.db.flush();
                steps = steps.mid(0, back + 1);
                up();
                break;
            }
            case 6: {
                const int i = g.bounded(2);
                story << QStringLiteral("bob offers %1").arg(i);
                plugin->emitSources(id, {src(i)});
                break;
            }
            case 7: {
                const QString u = users.at(g.bounded(4));
                story << u + (plugin->away.contains(u) ? QStringLiteral(" comes") : QStringLiteral(" goes"));
                if (!plugin->away.remove(u)) plugin->away.insert(u);
                if (plugin->away.contains(u))
                    for (const QPointer<etest::TestSource> &x : QList<QPointer<etest::TestSource>>(plugin->sources))
                        if (x && x->descriptor().user.id == u) x->close();
                break;
            }
            case 8:   // off the list, the partial data stays, and the same file is wanted again
                story << QStringLiteral("removed, wanted again");
                e.engine->removeDownload(id, FileRemoval::Keep);
                QTest::qWait(50);
                wanted();
                break;
            case 9: story << QStringLiteral("Restart Download"); e.engine->restartDownload(id); break;
            case 10: {
                story << QStringLiteral("part file deleted");
                e.down();
                const QDir dir(e.root + QStringLiteral("/incomplete"));
                for (const QString &f : dir.entryList({QStringLiteral("*.part")}, QDir::Files)) QFile::remove(dir.filePath(f));
                up();
                break;
            }
            case 11: story << QStringLiteral("eD2k copy found"); ed2k->emitSources(id, {src(5)}); break;
            case 12: story << QStringLiteral("removed"); e.engine->removeDownload(id, FileRemoval::Keep); break;
            }
        }
        any();
        plugin->away.clear();
        const QString told = QStringLiteral(" after: ") + story.join(QStringLiteral(", "));
        const QStringList last = ids();
        e.down();
        QRandomGenerator side(seed * 104729);   // (its own: the orders of the seeds stay as they were)
        for (const QString &id : last) if (side.bounded(2) || webAtEnd) dao.addSources(id, {src(4)});   // the web link, or only the users
        e.db.flush();
        up();
        for (const QString &id : last) {
            e.engine->resume(id);
            plugin->emitSources(id, {src(g.bounded(2)), src(2), src(3)});
        }
        for (const QString &id : last) {
            QVERIFY2(QTest::qWaitFor([&] { return e.engine->transfer(id).state == TransferState::Completed; }, 25000),
                     qPrintable(e.engine->transfer(id).statusText + told));
            // (restarted, then a power cut: the list says finished, the file is in the trash)
            if (story.contains(QStringLiteral("Restart Download")) && !QFile::exists(e.engine->transfer(id).savePath)) continue;
            QVERIFY2(e.result(id).size() == size, qPrintable(e.engine->transfer(id).savePath + told));
        }
        const QDir in(e.root + QStringLiteral("/incoming"));
        for (const QString &f : in.entryList(QDir::Files)) {   // the earlier ones, too
            QFile x(in.filePath(f));
            QVERIFY(x.open(QIODevice::ReadOnly));
            const QByteArray got = x.readAll();
            QStringList parts;
            for (int i = 0; i < 6; ++i)
                for (int at = 0; at + 64 <= got.size(); at += 20000) if (got.mid(at, 64) == data.at(i).mid(at, 64)) { parts << QString::number(i); break; }
            QVERIFY2(data.contains(got), qPrintable(QStringLiteral("a mix of the files %1").arg(parts.join(QLatin1Char('+'))) + told));
        }
        // nothing is left of the copies that were given up
        QStringList left;
        (void)QTest::qWaitFor([&] {
            left.clear();
            for (const PartialFile &p : e.engine->partialFiles())
                for (const QString &id : last) if (!p.kept && p.name.startsWith(id) && p.name.endsWith(QLatin1String(".part"))) left << p.name;
            return left.isEmpty();
        }, 3000);
        QVERIFY2(left.isEmpty(), qPrintable(left.join(QLatin1Char(' ')) + told));
    }

    // second review, E: the folder has another name meanwhile. Nothing of the file is held yet, or a hash
    // checks what comes: the new path counts
    void aSourceTakesANewPathWhenNothingIsHeld_data()
    {
        QTest::addColumn<bool>("hashed");
        QTest::newRow("nothing held") << false;
        QTest::newRow("a part held, with a hash") << true;
    }
    void aSourceTakesANewPathWhenNothingIsHeld()
    {
        QFETCH(bool, hashed);
        struct Plugin : etest::TestPlugin {
            using TestPlugin::TestPlugin;
            QStringList opened;
            RangeSource *openSource(const QString &id, const FileHashes &h, qint64 size, const SearchSource &src) override
            {
                opened << src.extra.value(QStringLiteral("path")).toString();
                return TestPlugin::openSource(id, h, size, src);
            }
        } slsk(Net::Soulseek, NetworkPlugin::CanFetchRanges);
        slsk.start();
        etest::TestPlugin ed2k(Net::ED2K, NetworkPlugin::CanFetchRanges);
        ed2k.start();
        etest::SourceConfig cfg;
        cfg.data = gnuttest::makeTestData(30000000, 1);
        FileHashes h;
        QList<SearchSource> src;
        if (hashed) {
            hash::Ed2kHasher x;
            x.update(cfg.data);
            h.ed2k = x.finish();
            etest::SourceConfig e2 = cfg;
            e2.hashSet = x.partHashes();
            e2.stallAfterBytes = true;
            e2.stallAt = 1000000;
            src << ed2k.addSource(QStringLiteral("test-ed2k://x"), e2, QStringLiteral("eve"));
        }
        cfg.queuedMs = 100000;   // he never sends anything
        SearchSource one = slsk.addSource(QStringLiteral("test-slsk://x"), cfg, QStringLiteral("bob"));
        one.extra.insert(QStringLiteral("path"), QStringLiteral("Live\\x.mkv"));
        one.extra.insert(QStringLiteral("candidate"), hashed);
        src << one;
        Engine e(QStringLiteral("newpath"));
        e.up({&slsk, &ed2k});
        const QString id = e.engine->download(request(cfg.data.size(), src, h));
        QVERIFY(QTest::qWaitFor([&] { return slsk.opened.size() == 1; }, 10000));
        e.engine->pause(id);
        SearchSource two = one;
        two.extra.insert(QStringLiteral("path"), QStringLiteral("Live (ab12cd)\\x.mkv"));
        slsk.emitSources(id, {two});
        QTest::qWait(300);
        e.engine->resume(id);
        QVERIFY(QTest::qWaitFor([&] { return slsk.opened.size() >= 2; }, 10000));
        QCOMPARE(slsk.opened.last(), QStringLiteral("Live (ab12cd)\\x.mkv"));
    }

    // review 19: the user the held part is from is not in the source list any more (an old database, a
    // cleaned list): the part is kept for the waiting time, not thrown away at once
    void aMissingUserIsWaitedFor()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv), c(QStringLiteral("carol"), srv);
        const qint64 size = 30000000;
        b.addFile(QStringLiteral("Films/") + kName, gnuttest::makeTestData(size, 1));
        c.addFile(QStringLiteral("Films/") + kName, gnuttest::makeTestData(size, 2));
        b.share();
        c.share();
        QVERIFY(a.up() && b.up());
        Engine e(QStringLiteral("missing"));
        e.up({&a.plugin});
        const QString id = e.engine->download(request(size, {source(QStringLiteral("bob")), source(QStringLiteral("carol"), true)}));
        QVERIFY(QTest::qWaitFor([&] { return e.engine->transfer(id).done > 3000000; }, 15000));
        e.down();
        e.db.flush();
        {
            QSqlDatabase q = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("edit"));
            q.setDatabaseName(e.root + QStringLiteral("/octomx.db"));
            QVERIFY(q.open());
            QSqlQuery x(q);
            QVERIFY(x.exec(QStringLiteral("DELETE FROM download_sources WHERE user_id = 'bob'")));
            QCOMPARE(x.numRowsAffected(), 1);
        }
        QSqlDatabase::removeDatabase(QStringLiteral("edit"));
        QVERIFY(c.up());
        e.up({&a.plugin});
        QTest::qWait(4000);
        QCOMPARE(c.library.bytesRead(), qint64(0));
        QVERIFY(e.engine->transfer(id).done > 3000000);
    }

    // review 20: the search list. A copy with a hash never takes a Soulseek row over: that hash may be a
    // fake. The Soulseek row stays as it is, the other row has the same users as candidates
    void aFakeHashDoesNotTakeTheRow()
    {
        const qint64 size = 276445467;
        auto hit = [&](Net net, const QString &user, const FileHashes &h) {
            SearchHit x;
            x.fileName = kName;
            x.size = size;
            x.hashes = h;
            SearchSource s;
            s.net = s.user.net = net;
            s.user.id = s.user.name = user;
            x.sources << s;
            return x;
        };
        FileHashes fake;
        fake.ed2k = QByteArray(16, 'f');
        for (int fakeAt = 0; fakeAt < 3; ++fakeAt) {   // whenever the fake comes
            SearchMerger m;
            for (int i = 0; i < 3; ++i) {
                if (i == fakeAt) m.add(hit(Net::ED2K, QStringLiteral("eve"), fake));
                else m.add(hit(Net::Soulseek, QStringLiteral("user%1").arg(i), {}));
            }
            int clean = 0, withHash = 0;
            for (const SearchHit &h : m.hits()) {
                int slsk = 0, plain = 0;
                for (const SearchSource &s : h.sources) {
                    if (s.net != Net::Soulseek) continue;
                    ++slsk;
                    if (!s.extra.value(QStringLiteral("candidate")).toBool()) ++plain;
                }
                if (h.hashes.isEmpty() && slsk == 2 && slsk == h.sources.size() && plain == 1) ++clean;
                if (h.hashes.ed2k == fake.ed2k && slsk == 2 && plain == 0) ++withHash;
            }
            QVERIFY2(clean == 1 && withHash == 1 && m.size() == 2, qPrintable(QStringLiteral("fake at %1: %2 rows").arg(fakeAt).arg(m.size())));
        }
    }
};

QTEST_GUILESS_MAIN(TestSoulseekEngine)
#include "tst_soulseek_engine.moc"

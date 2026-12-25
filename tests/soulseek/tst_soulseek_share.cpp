// SPDX-License-Identifier: GPL-3.0-or-later
// [share-gnut] Soulseek sharing: the names our files have for the others, an upload queue that outlives a lost
// server connection, upload slots that move nothing, and what the program counts about its files. Everything runs
// against the server of tests/soulseek/fake_server.h on 127.0.0.1; a downloader is a plugin of our own or a
// socket of the test that says only what a Soulseek program says (Taker).
#include "soulseek_node.h"
#include "slsk_upload.h"

#include <QtCore/QEventLoop>
#include <QtCore/QTimer>
#include <QtCore/QtEndian>
#include <QtNetwork/QTcpServer>
#include <QtCore/QRandomGenerator>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include <functional>
#include <memory>
#include <vector>

#ifdef MX_SLOTS_CORE_LIMITER
#include "core/rate_limiter.h"
#include "../slots_timeline.h"   // [rev-slots-615]
#endif

using namespace slsktest;
using mx::slsk::FileTrace;
namespace k = mx::keys;

namespace {
const QString kName = QStringLiteral("Big Buck Bunny 720p.mkv");

struct Hits {
    QList<mx::SearchHit> hits;
    bool done = false;
    quint32 id;
    Hits(Node &n, const QString &text, quint32 i = 1) : id(i)
    {
        c1 = QObject::connect(&n.plugin, &mx::NetworkPlugin::searchHits, [this](quint32 q, const QList<mx::SearchHit> &h) { if (q == id) hits << h; });
        c2 = QObject::connect(&n.plugin, &mx::NetworkPlugin::searchDone, [this](quint32 q) { if (q == id) done = true; });
        mx::SearchQuery q;
        q.id = id;
        q.text = text;
        n.plugin.search(q);
    }
    ~Hits() { QObject::disconnect(c1); QObject::disconnect(c2); }
    QMetaObject::Connection c1, c2;
};

mx::SearchSource source(const QString &user, const QString &path)
{
    mx::SearchSource s;
    s.net = s.user.net = mx::Net::Soulseek;
    s.user.id = s.user.name = user;
    s.extra.insert(QStringLiteral("path"), path);
    return s;
}

// A downloader: logged in at the fake server (no connection of its own there), it connects to the uploader,
// asks for a file and takes the file connection the uploader makes to its port. What it leaves out is `mode`.
// The uploader may also open a 'P' connection to it (after its own were closed): it is used the same way.
struct Taker {
    enum Mode { Normal, NoAnswer, NoOffset, NoRead, NoClose };
    struct In {
        FrameReader r;
        QByteArray raw;
        char type = 0;
    };
    Mode mode;
    QString name;
    QTcpSocket p;
    QTcpServer fl;
    QHash<QTcpSocket *, In> in;
    QList<QTcpSocket *> accepted;
    QPointer<QTcpSocket> f;
    bool tokenRead = false;
    qint64 size = 0, got = 0;
    int requests = 0;
    QElapsedTimer firstRequest;
    bool ok = false;
    qint64 slowBps = 0, allowance = 0;   // [rev-slots-615] reads at most slowBps a second (0: at once)
    QTimer slowTick;

    Taker(const QString &who, FakeServer &srv, quint16 uploaderPort, Mode m) : mode(m), name(who)
    {
        if (!fl.listen(QHostAddress::LocalHost, 0)) return;
        FakeServer::User u;
        u.port = fl.serverPort();
        srv.users.insert(name, u);
        QObject::connect(&fl, &QTcpServer::newConnection, &fl, [this] {
            while (QTcpSocket *s = fl.nextPendingConnection()) {
                accepted << s;
                in.insert(s, In());
                QObject::connect(s, &QTcpSocket::readyRead, s, [this, s] { incoming(s); });
            }
        });
        in.insert(&p, In());
        in[&p].type = 'P';
        p.connectToHost(QHostAddress::LocalHost, uploaderPort);
        ok = p.waitForConnected(3000);
        QObject::connect(&p, &QTcpSocket::readyRead, &p, [this] { incoming(&p); });
        p.write(frame8(1, Writer().str(name).str(QByteArray("P")).u32(0).d));
    }
    ~Taker() { qDeleteAll(accepted); }
    void queue(const QString &path) { p.write(frame32(peer::QueueUpload, Writer().str(path).d)); }
    void messages(QTcpSocket *s, In &x)
    {
        QByteArray m;
        while (x.r.next(4, [](quint32) { return qint64(1) << 20; }, &m) == FrameReader::Frame) {
            Reader r(m);
            if (r.u32() != peer::TransferRequest) continue;
            r.u32();   // direction: upload
            const quint32 t = r.u32();
            r.str();
            size = qint64(r.u64());
            if (!requests++) firstRequest.start();
            if (mode == NoAnswer) continue;
            s->write(frame32(peer::TransferResponse, Writer().u32(t).u8(1).d));
        }
    }
    void incoming(QTcpSocket *s)
    {
        In &x = in[s];
        if (x.type == 'P') {
            x.r.feed(s->readAll());
            return messages(s, x);
        }
        if (x.type == 0) {
            x.r.feed(s->readAll());
            QByteArray m;
            if (x.r.next(1, [](quint32) { return qint64(4096); }, &m) != FrameReader::Frame) return;
            Reader h(m);
            h.u8();
            h.str();
            { const QByteArray ty = h.bytes(16); x.type = ty.isEmpty() ? char(1) : ty.at(0); }
            if (x.type == 'P') return messages(s, x);
            if (f) return;   // one file connection at a time here
            f = s;
            x.raw = x.r.takeRest();
        } else {
            if (mode == NoRead && tokenRead) return;   // the read buffer is small: the uploader's writes stop
            if (slowBps > 0 && tokenRead) {   // [rev-slots-615] a slow reader
                const qint64 n = qMin<qint64>(allowance, s->bytesAvailable());
                if (n > 0) { x.raw += s->read(n); allowance -= n; }
            } else {
                x.raw += s->readAll();
            }
        }
        if (!tokenRead) {
            if (x.raw.size() < 4) return;
            x.raw.remove(0, 4);   // the token of the transfer
            tokenRead = true;
            if (mode == NoOffset) return;
            s->write(QByteArray(8, '\0'));   // from the start
            if (mode == NoRead) { s->setReadBufferSize(16 * 1024); return; }
            if (slowBps > 0) {   // [rev-slots-615]
                s->setReadBufferSize(4096);
                s->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 16384);
                QObject::connect(&slowTick, &QTimer::timeout, s, [this, s] {
                    allowance = qMin(allowance + slowBps / 20, slowBps / 10);
                    incoming(s);
                });
                slowTick.start(50);
            }
        }
        got += x.raw.size();
        x.raw.clear();
        if (mode == Normal && size > 0 && got >= size) s->disconnectFromHost();
    }
};

QList<mx::SharedFile> filesAt(const QStringList &paths)
{
    QList<mx::SharedFile> l;
    int i = 0;
    for (const QString &p : paths) {
        mx::SharedFile f;
        f.path = p;
        f.name = QFileInfo(p).fileName();
        f.size = 1000 + i;
        f.hashes.sha1 = QByteArray::number(++i).rightJustified(20, '0');
        f.hashed = true;
        l << f;
    }
    return l;
}

#ifdef MX_SLOTS_CORE_LIMITER
// [slots-615] the core's limiter, its Soulseek upload asks counted; loopback limited too
struct SlotsLimiter : mx::CoreRateLimiter {
    qint64 upAsks = 0;
    SlotsLimiter() : mx::CoreRateLimiter(nullptr) { setLimitLan(true); }
    qint64 acquireFor(Dir d, mx::Net net, qint64 bytes) override
    {
        if (d == Up && net == mx::Net::Soulseek) ++upAsks;
        return mx::CoreRateLimiter::acquireFor(d, net, bytes);
    }
};
// [slots-615] a user as Node is, with the core's limiter
struct CoreNode {
    gnuttest::MemSettings settings;
    gnuttest::FileLibrary library;
    SlotsLimiter limiter;
    SoulseekPlugin plugin;
    QString dir;
    CoreNode(const QString &name, const FakeServer &server)
    {
        dir = QDir::fromNativeSeparators(QCoreApplication::applicationDirPath()) + QStringLiteral("/soulseek-test-data/")
              + QCoreApplication::applicationName() + QLatin1Char('-') + name;
        QDir(dir).removeRecursively();
        QDir().mkpath(dir);
        settings.setValue(k::soulseek::UserName, name);
        settings.setValue(k::soulseek::Password, QStringLiteral("pass-one"));
        settings.setValue(k::soulseek::Server, server.address());
        settings.setValue(k::soulseek::Confirmed, mx::soulseekAccountMark(name, QStringLiteral("pass-one"), server.address()));
        settings.setValue(k::transfers::MaxUploads, 4);
        settings.setValue(k::transfers::MaxUploadsPerUser, 2);
        plugin.timing.reconnectBaseMs = 300;
        plugin.timing.queueFirstAskMs = 200;
        plugin.timing.queueAskMs = 1500;
        plugin.timing.requeueMs = 300;
        plugin.init(gnuttest::makeContext(&settings, &library, &limiter, dir));
    }
};
#endif
} // namespace

class TestSoulseekShare : public QObject {
    Q_OBJECT
private slots:
    // B9 (a): a file is named by its place below the shared folder, as other Soulseek programs name it, and every
    // folder in that name is a word to find it by. A file without a known shared folder keeps the old name; the old
    // name of a file still finds it (a queue entry or a link made before)
    void namesBelowTheSharedFolder()
    {
        const QList<mx::SharedFile> l = filesAt({QStringLiteral("/m/Videos/Films/Blender Foundation/Big Buck Bunny 720p.mkv"),
                                                 QStringLiteral("/m/Videos/Ubuntu/ubuntu desktop.iso"),
                                                 QStringLiteral("/m/Videos/top.txt"),
                                                 QStringLiteral("/other/Live/one.txt"),
                                                 QStringLiteral("/m/Videos/Debian/Live/one.txt")});
        ShareIndex x;
        x.set(l, QByteArray("salt"), {QStringLiteral("/m/Videos"), QStringLiteral("/m/Videos/Debian")});
        auto pathOf = [&](int i) { const ShareIndex::Entry *e = x.findFile(l.at(i).path); return e ? e->path : QString(); };
        QCOMPARE(pathOf(0), QStringLiteral("OctoMX\\Videos\\Films\\Blender Foundation\\Big Buck Bunny 720p.mkv"));
        QCOMPARE(pathOf(1), QStringLiteral("OctoMX\\Videos\\Ubuntu\\ubuntu desktop.iso"));
        QCOMPARE(pathOf(2), QStringLiteral("OctoMX\\Videos\\top.txt"));
        QCOMPARE(pathOf(3), QStringLiteral("OctoMX\\Live\\one.txt"));        // under no shared folder named: as before
        QCOMPARE(pathOf(4), QStringLiteral("OctoMX\\Debian\\Live\\one.txt"));   // the deepest shared folder counts
        // a higher folder finds the file
        QCOMPARE(x.search(QStringLiteral("films bunny"), 10, {}).size(), 1);
        QCOMPARE(x.search(QStringLiteral("videos"), 10, {}).size(), 3);
        // the old names
        const ShareIndex::Entry *e = x.find(QStringLiteral("OctoMX\\Blender Foundation\\Big Buck Bunny 720p.mkv"));
        QVERIFY(e);
        QCOMPARE(e->file.path, l.at(0).path);
        // "OctoMX\Live" was two folders before: it means none of them now (the suffixed names do)
        QVERIFY(!x.find(QStringLiteral("OctoMX\\Live\\one.txt")) || x.find(QStringLiteral("OctoMX\\Live\\one.txt"))->file.path == l.at(3).path);
        // the same files and folders give the same names in any order
        ShareIndex y;
        QList<mx::SharedFile> r(l.crbegin(), l.crend());
        y.set(r, QByteArray("salt"), {QStringLiteral("/m/Videos/Debian/"), QStringLiteral("/m/Videos")});
        for (const mx::SharedFile &f : l) QCOMPARE(y.findFile(f.path)->path, x.findFile(f.path)->path);
    }

    // the same, end to end: another user searches for the folder above and downloads by the name he got, and by the
    // name a file had before
    void searchFindsAHigherFolder()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const QByteArray data = gnuttest::makeTestData(300000, 5);
        QVERIFY(!b.addFile(QStringLiteral("Films/Blender Foundation/") + kName, data).isEmpty());
        b.library.roots = {b.dir + QStringLiteral("/share/Films")};
        b.share();
        QVERIFY(a.up() && b.up());
        Hits s(a, QStringLiteral("films bunny"));
        QVERIFY2(QTest::qWaitFor([&] { return !s.hits.isEmpty(); }, 8000), "a search for the folder above found nothing");
        const QString name = QStringLiteral("OctoMX\\Films\\Blender Foundation\\") + kName;
        QCOMPARE(s.hits.first().path, name);
        for (const QString &path : {name, QStringLiteral("OctoMX\\Blender Foundation\\") + kName}) {
            gnuttest::MemDownloader d(data.size());
            mx::RangeSource *src = a.plugin.openSource(path, {}, data.size(), source(QStringLiteral("bob"), path));
            QVERIFY(src);
            d.addSource(src);
            QVERIFY2(QTest::qWaitFor([&] { return d.done(); }, 20000), qPrintable(path));
            QCOMPARE(d.bytes(), data);
            delete src;
        }
    }

    // B9 (b): the server connection of the uploader is lost and comes back. The upload that is sending goes on to
    // its end, the one that waits keeps its place and is served after it
    void serverLossKeepsTheUploads()
    {
        QList<mx::TransferInfo> ended;   // (before the plugins: they report while they end)
        QStringList logLines;
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        b.settings.setValue(k::transfers::MaxUploads, 1);
        b.limiter.upBps = 400000;   // the upload lasts a few seconds
        const QByteArray data = gnuttest::makeTestData(2000000, 6);
        QVERIFY(!b.addFile(QStringLiteral("Films/") + kName, data).isEmpty());
        b.share();
        QVERIFY(a.up() && b.up());
        connect(&b.plugin, &mx::NetworkPlugin::uploadChanged, this, [&](const mx::TransferInfo &t) {
            if (t.state != mx::TransferState::Queued && t.state != mx::TransferState::Transferring && t.state != mx::TransferState::Connecting) ended << t;
        });
        connect(&b.plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &t) { logLines << t; });
        const QString path = QStringLiteral("OctoMX\\Films\\") + kName;
        gnuttest::MemDownloader d(data.size());
        mx::RangeSource *src = a.plugin.openSource(QStringLiteral("d"), {}, data.size(), source(QStringLiteral("bob"), path));
        d.addSource(src);
        QVERIFY(QTest::qWaitFor([&] { return d.received() > 200000; }, 10000));
        Taker carol(QStringLiteral("carol"), srv, b.plugin.port(), Taker::Normal);
        QVERIFY(carol.ok);
        carol.queue(path);
        QVERIFY(QTest::qWaitFor([&] { return b.plugin.uploads()->queued() == 1; }, 5000));
        const qint64 before = d.received();
        QVERIFY(before < data.size());
        srv.users[QStringLiteral("bob")].sock->abort();
        QVERIFY(QTest::qWaitFor([&] { return !b.plugin.loggedIn(); }, 5000));
        QVERIFY2(QTest::qWaitFor([&] { return b.plugin.loggedIn(); }, 10000), "no new login");
        QCOMPARE(srv.logins.size(), 3);
        QVERIFY2(QTest::qWaitFor([&] { return d.done(); }, 20000),
                 qPrintable(QStringLiteral("the upload did not go on: %1 of %2 bytes, ended: %3")
                                .arg(d.received()).arg(data.size()).arg(ended.isEmpty() ? QString() : ended.first().statusText)));
        QCOMPARE(d.bytes(), data);
        QVERIFY2(QTest::qWaitFor([&] { return carol.got >= data.size(); }, 20000),
                 qPrintable(QStringLiteral("the queued upload: %1 requests, %2 bytes, ended: %3")
                                .arg(carol.requests).arg(carol.got).arg(ended.isEmpty() ? QString() : ended.first().statusText)));
        QVERIFY(QTest::qWaitFor([&] { return ended.size() == 2; }, 10000));
        for (const mx::TransferInfo &t : std::as_const(ended)) QCOMPARE(t.state, mx::TransferState::Completed);
        const QString said = logLines.filter(QStringLiteral("server connection lost")).value(0);
        QVERIFY2(said.contains(QLatin1String(": 1 uploads go on, 1 queued keep their places")), qPrintable(said));
        delete src;
    }

    // B9 (c): a slot that moves nothing goes to the next in the queue
    void idleSlotsAreGivenBack_data()
    {
        QTest::addColumn<int>("mode");
        QTest::addColumn<int>("size");
        QTest::addColumn<int>("state");   // of the first upload's row after the slot went on, -1: queued again
        QTest::newRow("no answer to the request") << int(Taker::NoAnswer) << 300000 << -1;
        QTest::newRow("no offset on the file connection") << int(Taker::NoOffset) << 300000 << -1;
        QTest::newRow("takes no byte") << int(Taker::NoRead) << 48000000 << int(mx::TransferState::TimedOut);
        QTest::newRow("has everything, does not close") << int(Taker::NoClose) << 300000 << int(mx::TransferState::Transferring);
    }
    void idleSlotsAreGivenBack()
    {
        QFETCH(int, mode);
        QFETCH(int, size);
        QFETCH(int, state);
        QHash<QString, mx::TransferInfo> rows;   // (before the plugin: it reports while it ends)
        FakeServer srv;
        QVERIFY(srv.start());
        Node b(QStringLiteral("bob"), srv);
        b.settings.setValue(k::transfers::MaxUploads, 1);
        b.plugin.timing.slotAnswerMs = 2000;
        b.plugin.timing.slotStallMs = 3000;
        const QByteArray data = gnuttest::makeTestData(size, 8);
        QVERIFY(!b.addFile(QStringLiteral("Films/") + kName, data).isEmpty());
        b.share();
        QVERIFY(b.up());
        connect(&b.plugin, &mx::NetworkPlugin::uploadChanged, this, [&](const mx::TransferInfo &t) { rows.insert(t.peer.id, t); });
        const QString path = QStringLiteral("OctoMX\\Films\\") + kName;
        Taker eve(QStringLiteral("eve"), srv, b.plugin.port(), Taker::Mode(mode));
        QVERIFY(eve.ok);
        eve.queue(path);
        QVERIFY(QTest::qWaitFor([&] { return eve.requests > 0; }, 8000));
        Taker frank(QStringLiteral("frank"), srv, b.plugin.port(), Taker::Normal);
        QVERIFY(frank.ok);
        frank.queue(path);
        QVERIFY(QTest::qWaitFor([&] { return b.plugin.uploads()->queued() == 1; }, 5000));
        // the moment from which nothing moves
        QElapsedTimer idle;
        if (mode == Taker::NoAnswer) idle = eve.firstRequest;
        else if (mode == Taker::NoOffset) { QVERIFY(QTest::qWaitFor([&] { return eve.tokenRead; }, 8000)); idle.start(); }
        else {
            qint64 last = -1;
            QElapsedTimer still;   // no byte for 500 ms: the buffers are full (or everything is there)
            QVERIFY(QTest::qWaitFor([&] {
                const qint64 now = eve.got + (eve.f ? eve.f->bytesAvailable() : 0);
                if (now != last) { last = now; still.start(); }
                return now > 0 && still.elapsed() > 500;
            }, 30000));
            idle.start();
            if (mode == Taker::NoClose) QCOMPARE(eve.got, qint64(size));
            else QVERIFY(eve.got < size);
        }
        const int limit = mode == Taker::NoRead ? 3000 : mode == Taker::NoClose ? 0 : 2000;
        QVERIFY2(QTest::qWaitFor([&] { return frank.requests > 0; }, limit + 8000),
                 qPrintable(QStringLiteral("the slot was held %1 ms with nothing moving (eve's row: %2)")
                                .arg(idle.elapsed()).arg(rows.value(QStringLiteral("eve")).statusText)));
        const qint64 waited = idle.elapsed();
        QVERIFY2(waited >= limit - 1000, qPrintable(QStringLiteral("given back after %1 ms").arg(waited)));
        qInfo("the slot went on after %lld ms (the limit is %d ms)", waited, limit);
        // a plain event loop: QTest's waits sleep between two passes over the events, about 60 ms on the Mac runners, and
        // 48 MB through both ends on this thread did not arrive in 20 s there
        QEventLoop loop;
        QTimer look, end;
        connect(&look, &QTimer::timeout, &loop, [&] { if (frank.got >= size) loop.quit(); });
        connect(&end, &QTimer::timeout, &loop, &QEventLoop::quit);
        look.start(10);
        end.start(60000);
        loop.exec();
        QVERIFY2(frank.got >= size, qPrintable(QStringLiteral("%1 of %2 bytes after 60 s").arg(frank.got).arg(size)));
        const mx::TransferInfo e = rows.value(QStringLiteral("eve"));
        if (state == -1) {
            QCOMPARE(e.state, mx::TransferState::Queued);
            QCOMPARE(b.plugin.uploads()->queued(), 1);
        } else {
            QCOMPARE(int(e.state), state);
        }
        if (mode == Taker::NoClose) {
            eve.f->disconnectFromHost();
            QTRY_COMPARE_WITH_TIMEOUT(rows.value(QStringLiteral("eve")).state, mx::TransferState::Completed, 5000);
        }
    }

    // item 4: what is counted about a file and the share counts, and what the log says (no names, no users)
    void countsOfSharing()
    {
        QStringList lines;   // (before the plugins: they log while they end)
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        b.plugin.timing.peerTimeoutMs = 3000;
        connect(&b.plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &t) { lines << t; });
        const QByteArray data = gnuttest::makeTestData(300000, 4);
        const QString file = b.addFile(QStringLiteral("Films/") + kName, data);
        b.addFile(QStringLiteral("Films/ubuntu desktop.iso"), gnuttest::makeTestData(1000, 2));
        b.share();
        QVERIFY(a.up() && b.up());
        QTRY_COMPARE_WITH_TIMEOUT(b.plugin.shareCountsTrace().files, 2u, 5000);
        QCOMPARE(b.plugin.shareCountsTrace().folders, 1u);
        QVERIFY(b.plugin.shareCountsTrace().sentAt > 0);
        QTRY_COMPARE_WITH_TIMEOUT(srv.users[QStringLiteral("bob")].files, 2u, 5000);   // (the server reads it a moment later)
        QVERIFY2(lines.contains(QStringLiteral("share counts sent to the server: 1 folders, 2 files")), qPrintable(lines.join(QLatin1Char('\n'))));
        b.plugin.logAnswerSummary();   // from here on
        // an answer that cannot go out: neither can reach the other
        srv.unreachable << QStringLiteral("alice") << QStringLiteral("bob");
        {
            Hits s(a, QStringLiteral("big buck bunny"), 1);
            QVERIFY2(QTest::qWaitFor([&] { return b.plugin.answerStats().lost == 1; }, 10000),
                     qPrintable(QStringLiteral("matched %1, delivered %2, lost %3").arg(b.plugin.answerStats().matched)
                                    .arg(b.plugin.answerStats().delivered).arg(b.plugin.answerStats().lost)));
            QVERIFY(s.hits.isEmpty());
        }
        srv.unreachable.clear();
        {
            Hits s(a, QStringLiteral("bunny"), 2);
            QVERIFY(QTest::qWaitFor([&] { return !s.hits.isEmpty(); }, 8000));
        }
        QTRY_COMPARE_WITH_TIMEOUT(b.plugin.answerStats().delivered, 1, 5000);
        const FileTrace t = b.plugin.fileTrace(file);
        QCOMPARE(t.searchesMatched, 2);
        QCOMPARE(t.answersDelivered, 1);
        QCOMPARE(t.answersLost, 1);
        QVERIFY(t.lastMatch > 0);
        QCOMPARE(b.plugin.answerStats().matched, 2);
        lines.clear();
        b.plugin.logAnswerSummary();
        QCOMPARE(lines.size(), 1);
        QVERIFY2(lines.first().contains(QLatin1String(": 2 matched our files, 1 answers delivered, 1 not delivered (the user could not be reached), 0 not looked at")),
                 qPrintable(lines.first()));
        // an upload
        lines.clear();
        gnuttest::MemDownloader d(data.size());
        const QString path = QStringLiteral("OctoMX\\Films\\") + kName;
        mx::RangeSource *src = a.plugin.openSource(QStringLiteral("d"), {}, data.size(), source(QStringLiteral("bob"), path));
        d.addSource(src);
        QVERIFY(QTest::qWaitFor([&] { return d.done(); }, 20000));
        QTRY_COMPARE_WITH_TIMEOUT(b.plugin.fileTrace(file).uploadsCompleted, 1, 8000);
        const FileTrace u = b.plugin.fileTrace(file);
        QCOMPARE(u.uploadsStarted, 1);
        QCOMPARE(u.bytesUp, qint64(data.size()));
        QVERIFY(u.lastUpload > 0);
        mx::SharedFile f;
        for (const mx::SharedFile &x : b.library.sharedFiles()) if (x.path == file) f = x;
        const QString ftag = QString::fromLatin1(f.hashes.sha1.toHex().left(8));
        QVERIFY2(lines.contains(QStringLiteral("upload of file %1 started at byte 0").arg(ftag)), qPrintable(lines.join(QLatin1Char('\n'))));
        const QString end = lines.filter(QStringLiteral("upload of file %1 ended: ").arg(ftag)).value(0);
        QVERIFY2(end.startsWith(QStringLiteral("upload of file %1 ended: Finished, 300000 bytes in ").arg(ftag)), qPrintable(end));
        for (const QString &l : std::as_const(lines)) QVERIFY2(!l.contains(QLatin1String("alice")) && !l.contains(QLatin1String("Bunny")), qPrintable(l));
        delete src;
        // a file no longer shared loses its counts
        QList<mx::SharedFile> rest;
        for (const mx::SharedFile &x : b.library.sharedFiles()) if (x.path != file) rest << x;
        const int times = b.plugin.shareCountsTrace().times;
        b.plugin.setSharedFiles(rest);
        QTRY_COMPARE_WITH_TIMEOUT(b.plugin.shareCountsTrace().files, 1u, 5000);
        QCOMPARE(b.plugin.fileTrace(file).searchesMatched, 0);
        QVERIFY(b.plugin.shareCountsTrace().times > times);
    }

    // [pubview] what the window shows for a file on Soulseek: off while not logged in, in our list with its name
    // and the time the counts went out, a file whose name another file has cannot be had; the counts as evidence
    void publishInfoFromTheCounts()
    {
        FakeServer srv;
        QVERIFY(srv.start());
        Node a(QStringLiteral("alice"), srv), b(QStringLiteral("bob"), srv);
        const QByteArray data = gnuttest::makeTestData(3000, 4);
        const QString file = b.addFile(QStringLiteral("Films/Blender Foundation/") + kName, data);
        b.library.roots = {b.dir + QStringLiteral("/share/Films")};
        QList<mx::SharedFile> files = b.library.sharedFiles();
        const mx::SharedFile real = files.first();
        // two files with one name for the others ('\\' is not allowed in it and becomes '_'). The second is the
        // file "a\\b.txt" of a Linux folder; Windows has no such file name ('\\' would be a folder there), so the
        // test gives the name, not the path
        QList<mx::SharedFile> twins = filesAt({b.dir + QStringLiteral("/share/Films/x/a_b.txt"), b.dir + QStringLiteral("/share/Films/x/a-b.txt")});
        twins[1].name = QStringLiteral("a\\b.txt");
        files << twins;
        b.plugin.setSharedFiles(files);
        QCOMPARE(b.plugin.publishInfo(real).state, mx::PublishState::Off);
        QCOMPARE(b.plugin.publishInfo(real).reason, mx::PublishReason::SlskNotLoggedIn);
        QVERIFY(a.up() && b.up());
        QTRY_COMPARE_WITH_TIMEOUT(b.plugin.shareCountsTrace().files, 2u, 5000);
        const mx::PublishInfo i = b.plugin.publishInfo(real);
        QCOMPARE(i.state, mx::PublishState::InOurList);
        QCOMPARE(i.where, QStringLiteral("OctoMX\\Films\\Blender Foundation\\") + kName);
        QCOMPARE(i.since.toMSecsSinceEpoch(), b.plugin.shareCountsTrace().sentAt);
        QCOMPARE(i.evidence.requests, qint64(0));
        QCOMPARE(i.evidence.uploadsStarted, qint64(0));
        const mx::PublishInfo t0 = b.plugin.publishInfo(twins.at(0)), t1 = b.plugin.publishInfo(twins.at(1));
        QCOMPARE(int(t0.state) + int(t1.state), int(mx::PublishState::InOurList) + int(mx::PublishState::NotPossible));
        const mx::PublishInfo &out = t0.state == mx::PublishState::NotPossible ? t0 : t1;
        QCOMPARE(out.reason, mx::PublishReason::SlskSameVirtualPath);
        QCOMPARE(out.args, QVariantList{QStringLiteral("OctoMX\\Films\\x\\a_b.txt")});
        // a search and a download count
        {
            Hits s(a, QStringLiteral("films bunny"));
            QVERIFY(QTest::qWaitFor([&] { return !s.hits.isEmpty(); }, 8000));
        }
        gnuttest::MemDownloader d(data.size());
        mx::RangeSource *src = a.plugin.openSource(QStringLiteral("d"), {}, data.size(), source(QStringLiteral("bob"), i.where));
        d.addSource(src);
        QVERIFY(QTest::qWaitFor([&] { return d.done(); }, 20000));
        QTRY_COMPARE_WITH_TIMEOUT(b.plugin.publishInfo(real).evidence.bytesUploaded, qint64(data.size()), 8000);
        const mx::PublishInfo e = b.plugin.publishInfo(real);
        QCOMPARE(e.evidence.requests, qint64(1));
        QCOMPARE(e.evidence.uploadsStarted, qint64(1));
        QVERIFY(e.evidence.lastRequest.isValid() && e.evidence.lastUpload.isValid());
        delete src;
        Q_UNUSED(file);
    }

#ifdef MX_SLOTS_CORE_LIMITER
    // [slots-615] several Soulseek uploads under the core's limiter, each to a downloader that reads at once. Every upload
    // had a timer of its own with the same period (25 ms after a partial grant): the one whose timer came first took the
    // tokens every time (three uploads at 300 KB/s: 299, 1 and 0 KiB/s; at 64 KB/s one at a time for seconds). Checked
    // over 3 s: no upload under 0.4 of another (the fault gave 0.00 to 0.03), none starved for 2 s or more (less than a tenth of an even share in every
    // 250 ms), the total close to the limit, a few asks of the limiter a second per upload
    void uploadsShareTheLimit_data()
    {
        QTest::addColumn<int>("uploads");
        QTest::addColumn<int>("kbs");
        QTest::newRow("3 at 300 KB/s") << 3 << 300;
        QTest::newRow("4 at 64 KB/s") << 4 << 64;
    }
    void uploadsShareTheLimit()
    {
        QFETCH(int, uploads);
        QFETCH(int, kbs);
        constexpr int kBucketMs = 250, kWindowMs = 3000;
        FakeServer srv;
        QVERIFY(srv.start());
        CoreNode b(QStringLiteral("bob"), srv);
        const QString file = b.dir + QStringLiteral("/share/Films/") + kName;
        QDir().mkpath(QFileInfo(file).path());
        QVERIFY(gnuttest::writeFile(file, gnuttest::makeTestData(4 * 1024 * 1024, 9)));
        b.library.addFile(file);
        b.plugin.setSharedFiles(b.library.sharedFiles());
        b.plugin.start();
        QVERIFY(QTest::qWaitFor([&] { return b.plugin.loggedIn(); }, 8000));
        b.limiter.setLimits(0, kbs * 1024);
        const QString path = QStringLiteral("OctoMX\\Films\\") + kName;
        std::vector<std::unique_ptr<Taker>> takers;
        for (int i = 0; i < uploads; ++i) {
            takers.push_back(std::make_unique<Taker>(QStringLiteral("taker%1").arg(i), srv, b.plugin.port(), Taker::Normal));
            QVERIFY(takers.back()->ok);
            takers.back()->queue(path);
        }
        QVERIFY(QTest::qWaitFor([&] { for (auto &t : takers) if (t->got <= 0) return false; return true; }, 15000));
        auto spinFor = [](int ms, const std::function<void()> &each, int stepMs) {
            QEventLoop loop;
            QTimer step;
            step.setTimerType(Qt::PreciseTimer);
            QObject::connect(&step, &QTimer::timeout, &loop, [&] { if (each) each(); });
            QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
            step.start(stepMs);
            loop.exec();
        };
        spinFor(1000, nullptr, 1000);
        QList<qint64> last, sum(uploads, 0);
        for (auto &t : takers) last << t->got;
        QList<QList<qint64>> buckets(uploads);
        const qint64 a0 = b.limiter.upAsks;
        QElapsedTimer t;
        t.start();
        spinFor(kWindowMs, [&] {
            for (int i = 0; i < uploads; ++i) {
                const qint64 g = takers[size_t(i)]->got;
                buckets[i] << g - last[i];
                sum[i] += g - last[i];
                last[i] = g;
            }
        }, kBucketMs);
        const double secs = double(t.elapsed()) / 1000.0;
        const double limit = kbs * 1024.0, floor = limit / uploads * kBucketMs / 1000.0 / 10.0;
        qint64 lo = LLONG_MAX, hi = 0, total = 0, starved = 0;
        QStringList each;
        for (int i = 0; i < uploads; ++i) {
            QStringList perSec;
            for (qsizetype x = 0; x + 4 <= buckets[i].size(); x += 4)
                perSec << QString::number(double(buckets[i][x] + buckets[i][x + 1] + buckets[i][x + 2] + buckets[i][x + 3]) / 1024, 'f', 0);
            qInfo("  %d Soulseek uploads at %d KB/s, upload %d, KiB per second: %s", uploads, kbs, i + 1, qPrintable(perSec.join(QLatin1Char(' '))));
            qint64 run = 0;
            for (qint64 n : buckets[i]) { run = double(n) >= floor ? 0 : run + kBucketMs; starved = qMax(starved, run); }
            lo = qMin(lo, sum[i]);
            hi = qMax(hi, sum[i]);
            total += sum[i];
            each << QString::number(double(sum[i]) / 1024 / secs, 'f', 0);
        }
        const double ratio = hi > 0 ? double(lo) / double(hi) : 0.0, asks = double(b.limiter.upAsks - a0) / secs;
        qInfo("%d Soulseek uploads at %d KB/s: KiB/s each [%s], total %.0f KiB/s of %d, smallest/largest %.2f, longest starved %lld ms, "
              "limiter asks/s %.0f", uploads, kbs, qPrintable(each.join(QLatin1Char(' '))), double(total) / 1024 / secs, kbs, ratio, starved,
              asks);
        takers.clear();
        QStringList bad;
        if (ratio < 0.4) bad << QStringLiteral("one upload starves the others");
        if (starved >= 2000) bad << QStringLiteral("an upload starved for %1 ms").arg(starved);
        if (double(total) / secs < 0.8 * limit) bad << QStringLiteral("total under the limit");   // loose: a loaded machine
        if (double(total) / secs > 1.15 * limit) bad << QStringLiteral("total over the limit");
        if (asks > 100.0 * uploads) bad << QStringLiteral("the limiter is asked too often");
        QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; "))));
    }

    // ========================================================================================================
    // [rev-slots-615] The reviewer's rows: several Soulseek uploads under the core's limiter, measured in 50 ms buckets,
    // printed second by second with a summary line (REV ...). Off unless MX_REV_SLOTS is set.
public:
    struct RevSlsk {
        FakeServer srv;
        std::unique_ptr<CoreNode> b;
        std::vector<std::unique_ptr<Taker>> takers;
        slotsrev::Timeline tl;
        QString path;
        bool up(int nSlots, qint64 size)
        {
            if (!srv.start()) return false;
            b = std::make_unique<CoreNode>(QStringLiteral("rev%1").arg(QRandomGenerator::global()->bounded(100000)), srv);
            b->settings.setValue(k::transfers::MaxUploads, nSlots);
            const QString file = b->dir + QStringLiteral("/share/Films/") + kName;
            QDir().mkpath(QFileInfo(file).path());
            if (!gnuttest::writeFile(file, gnuttest::makeTestData(size, 11))) return false;
            b->library.addFile(file);
            b->plugin.setSharedFiles(b->library.sharedFiles());
            b->plugin.start();
            path = QStringLiteral("OctoMX\\Films\\") + kName;
            return QTest::qWaitFor([&] { return b->plugin.loggedIn(); }, 8000);
        }
        Taker *add(qint64 slowBps = 0)
        {
            takers.push_back(std::make_unique<Taker>(QStringLiteral("rtaker%1").arg(takers.size()), srv, b->plugin.port(), Taker::Normal));
            takers.back()->slowBps = slowBps;
            takers.back()->queue(path);
            return takers.back().get();
        }
        bool allGot() { for (auto &t : takers) if (t->got <= 0) return false; return true; }
        void run(int ms, QList<std::pair<int, std::function<void()>>> events = {})
        {
            slotsrev::run(tl, ms, 50, [this] { return int(takers.size()); }, [this](int i) { return takers[size_t(i)]->got; },
                          [this] { return b->limiter.upAsks; }, std::move(events));
        }
    };
private slots:

    void revShares_data()
    {
        QTest::addColumn<int>("uploads");
        QTest::addColumn<int>("kbs");
        for (int n : {2, 3, 4, 8})
            for (int kbs : {64, 300, 1024}) QTest::addRow("%d at %d KB/s", n, kbs) << n << kbs;
        QTest::newRow("2 at 10 MB/s") << 2 << 10240;
    }
    void revShares()
    {
        if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
        QFETCH(int, uploads);
        QFETCH(int, kbs);
        RevSlsk r;
        QVERIFY(r.up(uploads, kbs >= 10240 ? 128LL * 1024 * 1024 : 16LL * 1024 * 1024));
        r.b->limiter.setLimits(0, kbs * 1024);
        for (int i = 0; i < uploads; ++i) QVERIFY(r.add()->ok);
        QVERIFY(QTest::qWaitFor([&] { return r.allGot(); }, 20000));
        QTest::qWait(1500);
        r.run(8000);
        const slotsrev::Summary s = slotsrev::print(QStringLiteral("soulseek %1 at %2 KB/s").arg(uploads).arg(kbs), r.tl, kbs * 1024.0);
        QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
        QVERIFY2(s.total < 1.1 * kbs, "over the limit");
    }
    // top speed with no limit: N uploads of a 256 MiB file, from the first byte until all have it
    void revTopSpeed_data()
    {
        QTest::addColumn<int>("uploads");
        QTest::newRow("1 unlimited") << 1;
        QTest::newRow("3 unlimited") << 3;
    }
    void revTopSpeed()
    {
        if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
        QFETCH(int, uploads);
        RevSlsk r;
        const qint64 size = 256LL * 1024 * 1024;
        QVERIFY(r.up(uploads, size));
        r.b->limiter.setLimits(0, 0);
        for (int i = 0; i < uploads; ++i) QVERIFY(r.add()->ok);
        QVERIFY(QTest::qWaitFor([&] { for (auto &t : r.takers) if (t->got > 0) return true; return false; }, 20000));
        QElapsedTimer t;
        t.start();
        const std::clock_t c0 = std::clock();
        QVERIFY(QTest::qWaitFor([&] { for (auto &x : r.takers) if (x->got < size) return false; return true; }, 120000));
        const double secs = double(t.elapsed()) / 1000.0;
        qInfo("REV soulseek %d unlimited: %.0f MiB/s in all, cpu %.0f%%", uploads, double(uploads) * size / 1048576.0 / secs,
              100.0 * double(std::clock() - c0) / CLOCKS_PER_SEC / secs);
    }
    void revJoinLeave()
    {
        if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
        RevSlsk r;
        QVERIFY(r.up(4, 16LL * 1024 * 1024));
        r.b->limiter.setLimits(0, 300 * 1024);
        for (int i = 0; i < 3; ++i) QVERIFY(r.add()->ok);
        QVERIFY(QTest::qWaitFor([&] { return r.allGot(); }, 20000));
        QTest::qWait(1500);
        r.run(10000, {{3000, [&] { r.add(); }}, {5000, [&] { r.tl.markEnded(0); if (r.takers[0]->f) r.takers[0]->f->abort(); }}});
        const slotsrev::Summary s = slotsrev::print(QStringLiteral("soulseek join at 3 s, leave at 5 s, 300 KB/s"), r.tl, 300 * 1024.0);
        QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
    }
    void revSlowReader_data()
    {
        QTest::addColumn<int>("ms");
        QTest::newRow("8 s") << 8000;
        QTest::newRow("40 s") << 40000;
    }
    void revSlowReader()
    {
        if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
        QFETCH(int, ms);
        RevSlsk r;
        QVERIFY(r.up(3, 16LL * 1024 * 1024));
        r.b->limiter.setLimits(0, 300 * 1024);
        QVERIFY(r.add(20 * 1024)->ok);
        for (int i = 0; i < 2; ++i) QVERIFY(r.add()->ok);
        QVERIFY(QTest::qWaitFor([&] { return r.allGot(); }, 20000));
        QTest::qWait(5000);
        const qint64 c0 = r.b->limiter.chargedTotal(mx::RateLimiter::Up);
        r.run(ms);
        qInfo("REV soulseek slow reader: the limiter charged %.1f KiB/s in the run", double(r.b->limiter.chargedTotal(mx::RateLimiter::Up) - c0) / 1024 / r.tl.secs);
        const slotsrev::Summary s = slotsrev::print(QStringLiteral("soulseek 3 at 300 KB/s, #1 reads 20 KiB/s"), r.tl, 300 * 1024.0);
        QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
    }
    void revLimitChanges()
    {
        if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
        RevSlsk r;
        QVERIFY(r.up(3, 256LL * 1024 * 1024));
        r.b->limiter.setLimits(0, 64 * 1024);
        for (int i = 0; i < 3; ++i) QVERIFY(r.add()->ok);
        QVERIFY(QTest::qWaitFor([&] { return r.allGot(); }, 20000));
        QTest::qWait(1500);
        r.run(10000, {{2000, [&] { r.b->limiter.setLimits(0, 0); }}, {2300, [&] { r.b->limiter.setLimits(0, 300 * 1024); }},
                      {6000, [&] { r.b->limiter.setLimits(0, 16 * 1024); }}, {8000, [&] { r.b->limiter.setLimits(0, 300 * 1024); }}});
        const slotsrev::Summary s = slotsrev::print(QStringLiteral("soulseek limit 64, off 0.3 s, 300, 16, 300"), r.tl, 0);
        QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
    }
#endif
};

QTEST_MAIN(TestSoulseekShare)
#include "tst_soulseek_share.moc"

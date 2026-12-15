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
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include <memory>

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
            x.raw += s->readAll();
        }
        if (!tokenRead) {
            if (x.raw.size() < 4) return;
            x.raw.remove(0, 4);   // the token of the transfer
            tokenRead = true;
            if (mode == NoOffset) return;
            s->write(QByteArray(8, '\0'));   // from the start
            if (mode == NoRead) { s->setReadBufferSize(16 * 1024); return; }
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
};

QTEST_MAIN(TestSoulseekShare)
#include "tst_soulseek_share.moc"

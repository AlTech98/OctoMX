// SPDX-License-Identifier: GPL-3.0-or-later
// [share-gnut] Gnutella sharing as a firewalled leaf sees it: PUSH connect-backs that never connect (a
// black hole on the loopback: a listening socket whose backlog is full drops every further SYN), what
// cannot work is counted and said, reachability that goes away, push proxies, and the per-file traces.
// One leaf (B) shares a file behind the ultrapeer stub of the loopback test (up_stub.h); the stub
// sends it PUSH messages as an ultrapeer routes them. Timeouts are shortened through the plugin's
// test seams, every wait is for an event with a bound far above what it needs.
#include "gnut_plugin_impl.h"
#include "gnutella_plugin.h"
#include "test_support.h"
#include "up_stub.h"

#include <QtCore/QScopeGuard>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>

using namespace mx::gnut;
using namespace gnuttest;

namespace {

// A port on 127.0.0.1 that never answers a SYN: a listener with a backlog of one that accepts nothing,
// filled with connections until a further one stays in "connecting".
struct BlackHole {
    QTcpServer srv;
    QList<QTcpSocket *> fill;
    QString why;
    ~BlackHole() { qDeleteAll(fill); }
    bool make()
    {
        srv.setListenBacklogSize(1);
        if (!srv.listen(QHostAddress::LocalHost, 0)) { why = srv.errorString(); return false; }
        srv.pauseAccepting();
        for (int i = 0; i < 16; ++i) {
            auto *s = new QTcpSocket;
            fill << s;
            s->connectToHost(QHostAddress::LocalHost, srv.serverPort());
            if (!QTest::qWaitFor([s] { return s->state() == QAbstractSocket::ConnectedState; }, 400)) {
                if (s->state() == QAbstractSocket::ConnectingState) return true;   // the SYN was dropped
                why = QStringLiteral("connection %1 ended in state %2: %3").arg(i).arg(int(s->state())).arg(s->errorString());
                return false;
            }
        }
        why = QStringLiteral("16 connections were taken, the backlog never filled");
        return false;
    }
    quint16 port() const { return srv.serverPort(); }
};

// The other side of a good push: takes the GIV connection (with TLS when `tls` is set, as a pusher that
// sets the TLS flag does) and asks for the first 1000 bytes of the file.
struct Pusher {
    QTcpServer srv;
    QByteArray giv, reply;
    QTcpSocket *s = nullptr;
    QByteArray request;
    std::shared_ptr<TlsEngine> tls;
    Pusher(const QByteArray &get, std::shared_ptr<TlsEngine> engine) : request(get), tls(std::move(engine))
    {
        srv.listen(QHostAddress::LocalHost, 0);
        QObject::connect(&srv, &QTcpServer::newConnection, &srv, [this] {
            QTcpSocket *plain = srv.nextPendingConnection();
            if (!tls) return attach(plain);
            QObject::connect(plain, &QTcpSocket::readyRead, plain, [this, plain] {
                const QByteArray first = plain->readAll();
                plain->disconnect();
                auto *t = new TlsSocket(tls, TlsSocket::TlsOnly, &srv);
                attach(t);
                t->startServer(plain, first);
            });
        });
    }
    void attach(QTcpSocket *x)
    {
        s = x;
        QObject::connect(s, &QTcpSocket::readyRead, s, [this] {
            const QByteArray in = s->readAll();
            if (!giv.contains("\n\n")) {
                giv += in;
                if (giv.contains("\n\n")) s->write(request);
                return;
            }
            reply += in;
        });
    }
    quint16 port() const { return srv.serverPort(); }
};

} // namespace

struct ShareLeaf {
    MemSettings settings;
    FileLibrary lib;
    CountingLimiter limiter;
    GnutellaPlugin *plugin = nullptr;
    QStringList log;
    ~ShareLeaf() { delete plugin; }
    void setup(const QString &dir, quint16 upPort, const QString &fwMode)
    {
        settings.setValue(QStringLiteral("gnutella/enabled"), true);
        settings.setValue(QStringLiteral("gnutella/port"), 0);
        settings.setValue(QStringLiteral("gnutella/maxUltrapeers"), 1);
        settings.setValue(QStringLiteral("gnutella/bootstrapHosts"), QStringList{QStringLiteral("127.0.0.1:%1").arg(upPort)});
        settings.setValue(QStringLiteral("gnutella/autoBootstrap"), false);
        settings.setValue(QStringLiteral("gnutella/uploadSlots"), 2);
        settings.setValue(QStringLiteral("connection/firewalled"), fwMode);
        plugin = new GnutellaPlugin;
        QObject::connect(plugin, &mx::NetworkPlugin::logMessage, plugin, [this](const QString &l) { log << l; });
        plugin->init(makeContext(&settings, &lib, &limiter, dir));
    }
    int stat(const char *name) const { return plugin->debugStats().value(QLatin1String(name)).toInt(); }
    int sockets() const
    {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        return int(plugin->findChildren<QTcpSocket *>().size());
    }
};

class TstGnutellaShare : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void plainAbortWhileConnectingIsSilent();
    void pushTimeoutsDoNotStopPushes_data();
    void pushTimeoutsDoNotStopPushes();
    void pushDropsAreCountedAndSaid();
    void bothFirewalledQueriesCounted();
    void answeredCountsOnlySentHits();
    void fileTraceAndSearchTable();
    void reachabilityGoesAway();
    void noConnectBackIsSaid();   // [net-612]
    void pushProxiesFollowTheLinks();
    void selfNeverASource();   // [share-gnut] round 2 (last: its GIV makes B reachable)
    void cleanupTestCase();

private:
    UpStub::Peer *stubPeerOfB() const;
    void sendPush(quint32 index, quint16 port, bool tls);
    bool servedByGoodPush(bool tls, QString *why);
    void sendQuery(const QString &text, bool firewalledAsker);
    int hitsFromB() const;
    QString lastLogLine(const QString &start) const;

    QTemporaryDir *m_dir = nullptr;
    UpStub *m_up = nullptr;
    ShareLeaf *m_b = nullptr;
    QByteArray m_data;
    mx::SharedFile m_file;
    quint32 m_nextIndex = 5000;
    std::shared_ptr<TlsEngine> m_tls;   // the good pusher's, for the TLS rows
};

void TstGnutellaShare::initTestCase()
{
    m_dir = new QTemporaryDir(QDir::currentPath() + QStringLiteral("/gnut-share-XXXXXX"));
    QVERIFY(m_dir->isValid());
    m_up = new UpStub;
    QVERIFY(m_up->port() != 0);
    m_b = new ShareLeaf;
    m_b->setup(m_dir->filePath(QStringLiteral("b")), m_up->port(), QStringLiteral("firewalled"));
    m_data = makeTestData(200000, 21);
    const QString p = m_dir->filePath(QStringLiteral("share/Big Buck Bunny sample.bin"));
    QVERIFY(writeFile(p, m_data));
    m_file = m_b->lib.addFile(p);
    m_b->plugin->setSharedFiles({m_file});
    m_b->plugin->start();
    QTRY_COMPARE_WITH_TIMEOUT(m_b->plugin->connectedCount(), 1, 20000);
    QTRY_VERIFY_WITH_TIMEOUT(stubPeerOfB() != nullptr, 10000);
    m_b->plugin->setPushTimeoutMs(300);
    QString err;
    m_tls = TlsEngine::create(m_dir->filePath(QStringLiteral("pusher.pem")), &err);
    QVERIFY2(m_tls, qPrintable(err));
}

UpStub::Peer *TstGnutellaShare::stubPeerOfB() const
{
    return m_up->peerWithAgentAndQrp();   // B is the only leaf that shares
}

void TstGnutellaShare::sendQuery(const QString &text, bool firewalledAsker)
{
    QueryMsg q;
    q.flags = QfMark | (firewalledAsker ? QfFirewalled : 0);
    q.text = text;
    m_up->sendTo(stubPeerOfB(), Message::make(MsgQuery, buildQueryPayload(q), 3));
}

int TstGnutellaShare::hitsFromB() const
{
    int n = 0;
    if (UpStub::Peer *p = stubPeerOfB())
        for (const Message &m : std::as_const(p->received)) if (m.type == MsgQueryHit) ++n;
    return n;
}

QString TstGnutellaShare::lastLogLine(const QString &start) const
{
    for (qsizetype i = m_b->log.size() - 1; i >= 0; --i) if (m_b->log.at(i).startsWith(start)) return m_b->log.at(i);
    return QString();
}

void TstGnutellaShare::sendPush(quint32 index, quint16 port, bool tls)
{
    PushMsg p;
    p.serventGuid = m_b->plugin->serventGuid();
    p.index = index;
    p.ip = 0x7f000001;
    p.port = port;
    p.tls = tls;
    m_up->sendTo(stubPeerOfB(), Message::make(MsgPush, buildPushPayload(p), 6));
}

bool TstGnutellaShare::servedByGoodPush(bool tls, QString *why)
{
    Pusher good("GET /uri-res/N2R?urn:sha1:" + mx::hash::toBase32(m_file.hashes.sha1).toLatin1() +
                " HTTP/1.1\r\nRange: bytes=0-999\r\nConnection: close\r\n\r\n", tls ? m_tls : nullptr);
    // [small-611] the good push has the program's own time (20 s): the 300 ms the rows set are for connect-backs
    // that never connect. A TLS connect-back is a TCP connect and a handshake of both ends, here on one thread:
    // 45 ms beside a load of 16 busy processes, and with 300 ms a slower one was given up (no GIV, nothing in
    // flight: what the full runs saw; a pusher that answers its handshake 400 ms late fails it every time)
    m_b->plugin->setPushTimeoutMs(20000);
    const auto back = qScopeGuard([this] { m_b->plugin->setPushTimeoutMs(300); });
    const int received = m_b->stat("pushesReceived"), timedOut = m_b->stat("pushTimedOut"), failed = m_b->stat("pushConnectFailed");
    QElapsedTimer clock;
    clock.start();
    sendPush(m_b->plugin->indexOf(m_file), good.port(), tls);
    if (!QTest::qWaitFor([&] { return m_b->stat("pushesReceived") > received; }, 10000)) { *why = QStringLiteral("the PUSH never arrived"); return false; }
    if (!QTest::qWaitFor([&] { return good.giv.contains("\n\n"); }, 10000)) {
        *why = QStringLiteral("no GIV in %1 ms: %2 connect-backs still counted as in flight, %3 timed out, %4 failed")
                   .arg(QString::number(clock.elapsed()), QString::number(m_b->plugin->pushesInFlight()),
                        QString::number(m_b->stat("pushTimedOut") - timedOut), QString::number(m_b->stat("pushConnectFailed") - failed));
        return false;
    }
    qInfo("the good push%s: GIV after %lld ms", tls ? " (TLS)" : "", clock.elapsed());
    if (!good.giv.startsWith("GIV ")) { *why = QStringLiteral("not a GIV: %1").arg(QString::fromLatin1(good.giv.left(40))); return false; }
    if (!QTest::qWaitFor([&] { return good.reply.contains("\r\n\r\n") && good.reply.size() >= good.reply.indexOf("\r\n\r\n") + 4 + 1000; }, 10000)) {
        *why = QStringLiteral("the file was not served: %1").arg(QString::fromLatin1(good.reply.left(60)));
        return false;
    }
    if (!good.reply.startsWith("HTTP/1.1 206") || good.reply.mid(good.reply.indexOf("\r\n\r\n") + 4, 1000) != m_data.left(1000)) {
        *why = QStringLiteral("wrong answer: %1").arg(QString::fromLatin1(good.reply.left(60)));
        return false;
    }
    return true;
}

// The half of the audit's point 3 that was only suspected: a plain QTcpSocket aborted while it connects
// emits neither errorOccurred nor disconnected (only stateChanged). The push code no longer depends on it.
void TstGnutellaShare::plainAbortWhileConnectingIsSilent()
{
    BlackHole hole;
    if (!hole.make()) QSKIP(qPrintable(QStringLiteral("no black hole on this system: ") + hole.why));
    QTcpSocket s;
    QSignalSpy errors(&s, &QAbstractSocket::errorOccurred), gone(&s, &QAbstractSocket::disconnected),
        states(&s, &QAbstractSocket::stateChanged);
    s.connectToHost(QHostAddress::LocalHost, hole.port());
    QTest::qWait(300);
    QCOMPARE(s.state(), QAbstractSocket::ConnectingState);
    s.abort();
    QTest::qWait(200);
    QStringList seen;
    for (const auto &a : std::as_const(states)) seen << QString::number(a.value(0).value<QAbstractSocket::SocketState>());
    qInfo().noquote() << "abort() while connecting: errorOccurred" << errors.size() << "disconnected" << gone.size()
                      << "stateChanged" << seen.join(QLatin1Char(','));
    QCOMPARE(s.state(), QAbstractSocket::UnconnectedState);
    QCOMPARE(errors.size(), 0);
    QCOMPARE(gone.size(), 0);
}

void TstGnutellaShare::pushTimeoutsDoNotStopPushes_data()
{
    QTest::addColumn<bool>("tls");
    QTest::addColumn<bool>("silentServer");   // the TCP connection is taken, the TLS handshake never answered
    QTest::newRow("plain, SYN dropped") << false << false;
    QTest::newRow("TLS, SYN dropped") << true << false;
    QTest::newRow("TLS, handshake never answered") << true << true;
}

// 9 and then 30 connect-backs that never connect, each ended by our timer; then one good push is served.
void TstGnutellaShare::pushTimeoutsDoNotStopPushes()
{
    QFETCH(bool, tls);
    QFETCH(bool, silentServer);
    BlackHole hole;
    QTcpServer silent;
    QList<QTcpSocket *> held;
    quint16 port = 0;
    if (silentServer) {
        QVERIFY(silent.listen(QHostAddress::LocalHost, 0));
        connect(&silent, &QTcpServer::newConnection, &silent, [&] { while (QTcpSocket *x = silent.nextPendingConnection()) held << x; });
        port = silent.serverPort();
    } else {
        if (!hole.make()) QSKIP(qPrintable(QStringLiteral("no black hole on this system: ") + hole.why));
        port = hole.port();
    }
    const int socketsBefore = m_b->sockets();
    const int received0 = m_b->stat("pushesReceived");
    // 9 at once: 8 are dialled, the ninth is over the limit of 8 at a time
    for (int i = 0; i < 9; ++i) sendPush(m_nextIndex++, port, tls);
    QVERIFY(QTest::qWaitFor([&] { return m_b->stat("pushesReceived") >= received0 + 9; }, 10000));
    QVERIFY2(QTest::qWaitFor([&] { return m_b->plugin->pushesInFlight() == 0; }, 5000),
             qPrintable(QStringLiteral("%1 PUSH connect-backs still counted 5 s after their 300 ms timeout").arg(m_b->plugin->pushesInFlight())));
    // 30 more, in waves the limit lets through
    int sent = 0;
    while (sent < 30) {
        const int wave = qMin(8, 30 - sent);
        const int before = m_b->stat("pushesReceived");
        for (int i = 0; i < wave; ++i) sendPush(m_nextIndex++, port, tls);
        sent += wave;
        QVERIFY(QTest::qWaitFor([&] { return m_b->stat("pushesReceived") >= before + wave; }, 10000));
        QVERIFY2(QTest::qWaitFor([&] { return m_b->plugin->pushesInFlight() == 0; }, 5000),
                 qPrintable(QStringLiteral("after %1 more: %2 still counted").arg(sent).arg(m_b->plugin->pushesInFlight())));
    }
    QVERIFY2(QTest::qWaitFor([&] { return m_b->sockets() <= socketsBefore; }, 5000),
             qPrintable(QStringLiteral("%1 sockets left of the pushes").arg(m_b->sockets() - socketsBefore)));
    QString why;
    QVERIFY2(servedByGoodPush(tls, &why), qPrintable(why));
    qDeleteAll(held);
}

// [share-gnut] every PUSH that leads to no connect-back is counted by its reason, and the minute's summary
// says so with numbers only
void TstGnutellaShare::pushDropsAreCountedAndSaid()
{
    BlackHole hole;
    if (!hole.make()) QSKIP(qPrintable(QStringLiteral("no black hole on this system: ") + hole.why));
    m_b->plugin->logAnsweredSummary();   // a fresh minute
    const QVariantMap before = m_b->plugin->debugStats();
    const auto grew = [&](const char *k) { return m_b->stat(k) - before.value(QLatin1String(k)).toInt(); };
    QTcpServer closed;                   // a port nothing listens on
    QVERIFY(closed.listen(QHostAddress::LocalHost, 0));
    const quint16 closedPort = closed.serverPort();
    closed.close();
    // Windows says "refused" only after about 2 s (it sends the SYN again after the reset), and under wine the
    // test saw no error within 8 s: there a refused connect-back may end as timed out (counted the same way)
    m_b->plugin->setPushTimeoutMs(3000);
    sendPush(m_nextIndex++, closedPort, false);
    // an address nobody can dial
    {
        PushMsg p;
        p.serventGuid = m_b->plugin->serventGuid();
        p.index = m_nextIndex++;
        p.ip = 0x00000001;
        p.port = 6346;
        m_up->sendTo(stubPeerOfB(), Message::make(MsgPush, buildPushPayload(p), 6));
        p.serventGuid = QByteArray(16, 'x');   // another servent's
        m_up->sendTo(stubPeerOfB(), Message::make(MsgPush, buildPushPayload(p), 6));
    }
    // a refused connection again, and the same push once more
    const quint32 refusedIndex = m_nextIndex++;
    sendPush(refusedIndex, closedPort, false);
    sendPush(refusedIndex, closedPort, false);
    QVERIFY2(QTest::qWaitFor([&] { return grew("pushConnectFailed") + grew("pushTimedOut") >= 2 && m_b->plugin->pushesInFlight() == 0; }, 15000),
             qPrintable(QStringLiteral("%1 failed, %2 timed out").arg(grew("pushConnectFailed")).arg(grew("pushTimedOut"))));
    m_b->plugin->setPushTimeoutMs(300);
    // 9 into the black hole: 8 time out, one is over the limit
    for (int i = 0; i < 9; ++i) sendPush(m_nextIndex++, hole.port(), false);
    QVERIFY(QTest::qWaitFor([&] { return grew("pushTimedOut") >= 8 && m_b->plugin->pushesInFlight() == 0; }, 10000));
    QString why;
    QVERIFY2(servedByGoodPush(false, &why), qPrintable(why));
    qInfo() << "B:" << m_b->plugin->debugStats();
    QCOMPARE(grew("pushesNotOurs"), 1);
    QCOMPARE(grew("pushesBadAddress"), 1);
    QCOMPARE(grew("pushesRepeated"), 1);
    QCOMPARE(grew("pushesOverLimit"), 1);
    const int failed = grew("pushConnectFailed"), timedOut = grew("pushTimedOut");
    QCOMPARE(failed + timedOut, 10);
#ifndef Q_OS_WIN
    QCOMPARE(failed, 2);                              // nothing listens on the closed port
#endif
    QCOMPARE(grew("pushesUnknownIndex"), 10);         // the dialled ones but the good one (dialled anyway)
    QCOMPARE(grew("givsSent"), 1);
    QCOMPARE(grew("pushesReceived"), 14);
    m_b->plugin->logAnsweredSummary();
    const QString line = lastLogLine(QStringLiteral("PUSH in the last "));
    qInfo().noquote() << line;
    const QString ends = (failed ? QStringLiteral("%1 connect-back failed, ").arg(failed) : QString())
                         + QStringLiteral("%1 connect-back timed out, ").arg(timedOut);
    QVERIFY2(line.contains(QStringLiteral(": 14 received, 1 connected back (GIV sent), ") + ends
                           + QLatin1String("1 dropped: 8 connect-backs running, 1 dropped: repeated, 1 dropped: address not usable, "
                                           "1 not for us, 10 for an index we do not list")), qPrintable(line));
    QVERIFY(!line.contains(QLatin1String("127.0.0.1")));
    QVERIFY(lastLogLine(QStringLiteral("PUSH for file ")).startsWith(QStringLiteral("PUSH for file ") + mx::hash::toBase32(m_file.hashes.sha1).left(8)));
    m_b->plugin->logAnsweredSummary();   // nothing since: no line
    QCOMPARE(lastLogLine(QStringLiteral("PUSH in the last ")), line);
}

// [share-gnut] a firewalled asker and a firewalled us: not answered, counted, and whether we had the file
void TstGnutellaShare::bothFirewalledQueriesCounted()
{
    QVERIFY(m_b->plugin->firewalled());
    m_b->plugin->logAnsweredSummary();
    const int both = m_b->stat("queriesBothFirewalled"), matched = m_b->stat("queriesBothFirewalledMatched");
    const int answered = m_b->stat("queriesAnswered"), hits = hitsFromB();
    const int seen = m_b->stat("queriesSeen");
    sendQuery(QStringLiteral("buck bunny"), true);
    sendQuery(QStringLiteral("zebra crossing"), true);
    QVERIFY(QTest::qWaitFor([&] { return m_b->stat("queriesSeen") >= seen + 2; }, 10000));
    QTest::qWait(300);
    QCOMPARE(hitsFromB(), hits);
    QCOMPARE(m_b->stat("queriesBothFirewalled"), both + 2);
    QCOMPARE(m_b->stat("queriesBothFirewalledMatched"), matched + 1);
    // a reachable asker is answered
    sendQuery(QStringLiteral("buck bunny"), false);
    QVERIFY(QTest::qWaitFor([&] { return hitsFromB() == hits + 1; }, 10000));
    QCOMPARE(m_b->stat("queriesAnswered"), answered + 1);
    m_b->plugin->logAnsweredSummary();
    const QString line = lastLogLine(QStringLiteral("not answered in the last "));
    qInfo().noquote() << line;
    QVERIFY2(line.endsWith(QLatin1String(": 2 because both sides are firewalled (1 of them for a file we share)")), qPrintable(line));
}

// [share-gnut] "answered" counts only hits the link took: a congested link drops them
void TstGnutellaShare::answeredCountsOnlySentHits()
{
    const int answered = m_b->stat("queriesAnswered"), dropped = m_b->stat("hitsDropped"), hits = hitsFromB();
    const quint32 traced = m_b->plugin->fileTrace(m_file.hashes.sha1).hitsSent;
    UltrapeerConnection::setCongestedBytes(-1);   // every low priority message is dropped
    const int seen = m_b->stat("queriesSeen");
    sendQuery(QStringLiteral("buck bunny sample"), false);
    QVERIFY(QTest::qWaitFor([&] { return m_b->stat("queriesSeen") > seen; }, 10000));
    QTest::qWait(300);
    UltrapeerConnection::setCongestedBytes(256 * 1024);
    QCOMPARE(hitsFromB(), hits);
    QCOMPARE(m_b->stat("queriesAnswered"), answered);
    QCOMPARE(m_b->stat("hitsDropped"), dropped + 1);
    QCOMPARE(m_b->plugin->fileTrace(m_file.hashes.sha1).hitsSent, traced);
    sendQuery(QStringLiteral("buck bunny sample"), false);
    QVERIFY(QTest::qWaitFor([&] { return hitsFromB() == hits + 1; }, 10000));
    QCOMPARE(m_b->stat("queriesAnswered"), answered + 1);
    QCOMPARE(m_b->plugin->fileTrace(m_file.hashes.sha1).hitsSent, traced + 1);
}

// [share-gnut] per file: hits, pushes, requests, bytes; and in the search table of how many ultrapeers
void TstGnutellaShare::fileTraceAndSearchTable()
{
    const QByteArray sha1 = m_file.hashes.sha1;
    const FileTrace t = m_b->plugin->fileTrace(sha1);
    qInfo() << "trace:" << t.hitsSent << "hits" << t.pushes << "pushes" << t.gets << "requests" << t.bytesUp << "bytes";
    QVERIFY(t.hitsSent >= 2 && t.lastHit > 0);
    QVERIFY(t.pushes >= 4 && t.lastPush > 0);          // the good pushes of the tests before
    QVERIFY(t.gets >= 4 && t.lastGet > 0);
    QVERIFY(t.bytesUp >= 4000 && t.lastUpload > 0);
    QrpReach r = m_b->plugin->qrpReach(sha1);
    QCOMPARE(r.ultrapeers, 1);
    QCOMPARE(r.sentTo, 1);
    QVERIFY(r.fileGeneration >= 1 && r.fileGeneration <= r.generation);
    QVERIFY(r.firstSentAt > 0 && r.firstSentAt == r.lastSentAt);
    QCOMPARE(m_b->plugin->qrpLinks().size(), 1);
    QCOMPARE(m_b->plugin->qrpLinks().first().generation, r.generation);
    // a second file: a new generation; it is in no table until the table is sent again (within 3 s)
    const QString p2 = m_dir->filePath(QStringLiteral("share/Debian netinst sample.iso"));
    QVERIFY(writeFile(p2, makeTestData(5000, 22)));
    const mx::SharedFile f2 = m_b->lib.addFile(p2);
    m_b->plugin->setSharedFiles({m_file, f2});
    const QrpReach r2 = m_b->plugin->qrpReach(f2.hashes.sha1);
    QCOMPARE(r2.generation, r.generation + 1);
    QCOMPARE(r2.fileGeneration, r2.generation);
    QCOMPARE(r2.sentTo, 0);
    QCOMPARE(m_b->plugin->qrpReach(sha1).sentTo, 1);    // the first file was in the table sent before
    // [pubview] what the window shows: the new file waits for the table, the first one is in it
    {
        const mx::PublishInfo w = m_b->plugin->publishInfo(f2);
        QCOMPARE(w.state, mx::PublishState::Waiting);
        QCOMPARE(w.reason, mx::PublishReason::GnutTableNotSent);
        QCOMPARE(w.confirmedBy, 0);
        QCOMPARE(w.outOf, 1);
        const mx::PublishInfo i = m_b->plugin->publishInfo(m_file);
        QCOMPARE(i.state, mx::PublishState::InOurList);
        QCOMPARE(i.reason, mx::PublishReason::None);   // firewalled, with a push proxy
        QCOMPARE(i.confirmedBy, 1);
        QCOMPARE(i.outOf, 1);
        QCOMPARE(i.since.toSecsSinceEpoch(), r.lastSentAt);
        QCOMPARE(i.evidence.requests, qint64(t.hitsSent) + t.pushes + t.gets);
        QCOMPARE(i.evidence.uploadsStarted, qint64(-1));   // not counted: a GET can be queued
        QCOMPARE(i.evidence.bytesUploaded, t.bytesUp);
        QCOMPARE(i.evidence.lastRequest.toSecsSinceEpoch(), qMax(t.lastHit, qMax(t.lastPush, t.lastGet)));
        QCOMPARE(i.evidence.lastUpload.toSecsSinceEpoch(), t.lastUpload);
        mx::SharedFile other = m_file;
        other.hashes.sha1 = QByteArray(20, 'z');
        QCOMPARE(m_b->plugin->publishInfo(other).state, mx::PublishState::NotKnown);   // not in our list
    }
    QVERIFY(QTest::qWaitFor([&] { return m_b->plugin->qrpReach(f2.hashes.sha1).sentTo == 1; }, 10000));
    QCOMPARE(m_b->plugin->publishInfo(f2).state, mx::PublishState::InOurList);
    QCOMPARE(m_b->plugin->publishInfo(f2).evidence.requests, qint64(0));
    QCOMPARE(m_b->plugin->fileTrace(f2.hashes.sha1).hitsSent, 0u);
    QCOMPARE(m_b->plugin->fileTrace(sha1).hitsSent, t.hitsSent);   // a new list keeps what was counted
    // a file that leaves the list leaves its trace
    m_b->plugin->setSharedFiles({m_file});
    QCOMPARE(m_b->plugin->qrpReach(f2.hashes.sha1).fileGeneration, 0u);
    QCOMPARE(m_b->plugin->qrpReach(f2.hashes.sha1).sentTo, 0);
    QCOMPARE(m_b->plugin->fileTrace(f2.hashes.sha1).qrpGeneration, 0u);
    QVERIFY(QTest::qWaitFor([&] { return m_b->plugin->qrpLinks().first().generation == m_b->plugin->qrpReach(sha1).generation; }, 10000));
    QVERIFY(lastLogLine(QStringLiteral("QRP table ")).contains(QLatin1String("generation")));
}

// [share-gnut] "not firewalled" is evidence that goes old: without an incoming connection and without a
// connect-back we are firewalled again (and ask for push proxies); a connect-back later makes us reachable
void TstGnutellaShare::reachabilityGoesAway()
{
    ShareLeaf a;
    a.setup(m_dir->filePath(QStringLiteral("a")), m_up->port(), QStringLiteral("auto"));
    a.plugin->timing.reachableEvidenceMs = 1500;
    a.plugin->timing.connectBackWaitMs = 1000;
    m_up->proxyAckOn = false;
    const int requests0 = m_up->proxyRequests;
    a.plugin->start();
    QTRY_COMPARE_WITH_TIMEOUT(a.plugin->connectedCount(), 1, 20000);
    QTRY_VERIFY_WITH_TIMEOUT(!a.plugin->firewalled(), 10000);
    QVERIFY(m_up->proxyRequests > requests0);       // asked at the handshake: not known to be reachable then
    QCOMPARE(a.stat("pushProxies"), 0);
    m_up->proxyAckOn = true;
    const int requests = m_up->proxyRequests;
    m_up->connectBackOn = false;
    QVERIFY2(QTest::qWaitFor([&] { return a.plugin->firewalled(); }, 20000), "still reachable without any evidence");
    QCOMPARE(a.stat("reachableLost"), 1);
    QVERIFY(a.log.filter(QStringLiteral("firewalled again: no incoming connection for 0 min and no connect-back within 1 s")).size() == 1);
    QVERIFY(QTest::qWaitFor([&] { return m_up->proxyRequests > requests; }, 10000));   // a firewalled leaf needs a push proxy
    QTRY_COMPARE_WITH_TIMEOUT(a.stat("pushProxies"), 1, 10000);
    QVERIFY(a.plugin->status().firewalled);
    m_up->connectBackOn = true;
    QVERIFY2(QTest::qWaitFor([&] { return !a.plugin->firewalled(); }, 20000), "the connect-back did not make it reachable again");
    a.plugin->stop();
}

// [net-612] the TCP connect-backs asked for at the start do not arrive: the log said nothing (it says "not firewalled"
// when one arrives, and "firewalled again" only when reachability is lost later). Now said once, after the wait
void TstGnutellaShare::noConnectBackIsSaid()
{
    ShareLeaf a;
    a.setup(m_dir->filePath(QStringLiteral("nocb")), m_up->port(), QStringLiteral("auto"));
    a.plugin->timing.reachableEvidenceMs = 1500;   // the checks that follow ask again: still one line
    a.plugin->timing.connectBackWaitMs = 1000;
    m_up->connectBackOn = false;
    a.plugin->start();
    QTRY_COMPARE_WITH_TIMEOUT(a.plugin->connectedCount(), 1, 20000);
    const auto said = [&] { return a.log.filter(QStringLiteral("no TCP connect-back arrived within 1 s")).size(); };
    QVERIFY2(QTest::qWaitFor([&] { return said() > 0; }, 10000), qPrintable(a.log.join(QLatin1Char('\n'))));
    QTest::qWait(4000);
    QCOMPARE(said(), 1);
    QVERIFY(a.plugin->firewalled());
    qInfo().noquote() << a.log.filter(QStringLiteral("no TCP connect-back")).first();
    m_up->connectBackOn = true;
    QVERIFY2(QTest::qWaitFor([&] { return !a.plugin->firewalled(); }, 20000), "a later connect-back did not make it reachable");
    a.plugin->stop();
}

// [share-gnut] push proxies follow the ultrapeer links: asked again when the links change and when one did
// not answer; a closed link's proxy leaves the browse answers at once
void TstGnutellaShare::pushProxiesFollowTheLinks()
{
    const auto proxiesInBrowse = [this] {
        QSet<QString> out;
        for (const QByteArray &raw : m_b->plugin->browsePackets()) {
            Framer f;
            f.feed(raw);
            Message m;
            while (f.next(&m)) {
                QueryHit h;
                if (parseQueryHit(m.payload, &h)) for (const HostPort &x : std::as_const(h.pushProxies)) out << x.toString();
            }
        }
        return out;
    };
    QTRY_COMPARE_WITH_TIMEOUT(m_b->stat("pushProxies"), 1, 10000);
    const QString proxy = QStringLiteral("127.0.0.1:%1").arg(m_up->port());
    QCOMPARE(proxiesInBrowse(), QSet<QString>{proxy});
    m_b->plugin->timing.proxyRetryMs = 1000;
    m_up->proxyAckOn = false;
    const int requests = m_up->proxyRequests;
    stubPeerOfB()->s->abort();
    QTRY_COMPARE_WITH_TIMEOUT(m_b->plugin->connectedCount(), 0, 10000);
    QVERIFY2(proxiesInBrowse().isEmpty(), "the closed link's push proxy is still in the browse answers");
    QCOMPARE(m_b->plugin->publishInfo(m_file).state, mx::PublishState::Off);   // [pubview]
    QCOMPARE(m_b->plugin->publishInfo(m_file).reason, mx::PublishReason::GnutNoUltrapeer);
    m_b->plugin->connectServer(proxy);
    QTRY_COMPARE_WITH_TIMEOUT(m_b->plugin->connectedCount(), 1, 20000);
    QVERIFY(QTest::qWaitFor([&] { return m_up->proxyRequests > requests; }, 10000));             // the new link
    QVERIFY(QTest::qWaitFor([&] { return m_up->proxyRequests > requests + 1; }, 10000));         // asked again: no answer
    QVERIFY(proxiesInBrowse().isEmpty());
    // [pubview] firewalled without a push proxy: in our list, the reason says why fetching is harder
    QTRY_COMPARE_WITH_TIMEOUT(m_b->plugin->publishInfo(m_file).state, mx::PublishState::InOurList, 10000);
    QCOMPARE(m_b->plugin->publishInfo(m_file).reason, mx::PublishReason::GnutNoPushProxy);
    m_up->proxyAckOn = true;
    QTRY_COMPARE_WITH_TIMEOUT(m_b->stat("pushProxies"), 1, 10000);
    QCOMPARE(proxiesInBrowse(), QSet<QString>{proxy});
    QCOMPARE(m_b->plugin->publishInfo(m_file).reason, mx::PublishReason::None);
}

void TstGnutellaShare::cleanupTestCase()
{
    if (m_b && m_b->plugin) m_b->plugin->stop();
    delete m_b;
    delete m_up;
    delete m_dir;
}

QTEST_GUILESS_MAIN(TstGnutellaShare)
// [share-gnut] round 2: we never download from ourselves. A hit with our servent GUID, from our address and
// port, or from our address and the port the router maps to ours, is no source; a PUSH that asks us to connect
// to our own port is dropped; a request that names our own X-Node or our GUID in X-FW-Node-Info is refused
// with 403; a GIV with our GUID is closed. Another servent's hit, and a request of another node, still work.
void TstGnutellaShare::selfNeverASource()
{
    GnutellaPlugin *b = m_b->plugin;
    const quint16 bPort = quint16(b->status().listenPort);
    QVERIFY(bPort != 0);
    const QByteArray myGuid = b->serventGuid();
    QByteArray other(16, 'o');
    QList<mx::SearchSource> found;
    connect(b, &mx::NetworkPlugin::sourcesFound, this, [&found](const QString &, const QList<mx::SearchSource> &l) { found << l; });
    mx::PortMapping pm;
    pm.proto = QStringLiteral("TCP");
    pm.internalPort = bPort;
    pm.externalPort = 40000;
    pm.result = mx::PortMapping::Mapped;
    b->portMappingChanged(pm);
    QVERIFY(b->isSelf(HostPort{0x7f000001, 40000}));
    QVERIFY(!b->isSelf(HostPort{0x7f000001, 40001}));
    QVERIFY(!b->isSelf(HostPort{0xC0000205, bPort}));   // 192.0.2.5, not ours
    QVERIFY(b->isSelf(HostPort(), myGuid));

    const int dropped = m_b->stat("selfDropped");
    mx::FileHashes h;
    h.sha1 = QByteArray(20, 's');
    b->findSources(QStringLiteral("dl-self"), h, 5000, QStringLiteral("self.bin"));
    const auto hit = [&](quint32 ip, quint16 port, const QByteArray &guid) {
        HitResult r;
        r.index = 1;
        r.size = 5000;
        r.name = QStringLiteral("self.bin");
        r.hashes.sha1 = h.sha1;
        HitTrailer t;
        t.serventGuid = guid;
        m_up->sendTo(stubPeerOfB(), Message::make(MsgQueryHit, buildQueryHitPayload(HostPort{ip, port}, 100, {r}, t), 3));
    };
    hit(0xC0000205, 6346, myGuid);       // our GUID from another address (the router's view of us)
    other[0] = '1';
    hit(0x7f000001, bPort, other);       // our address and port, another GUID
    other[0] = '2';
    hit(0x7f000001, 40000, other);       // our address and the mapped port
    other[0] = '3';
    hit(0xC0000206, 6346, other);        // somebody else: a source
    QTRY_VERIFY_WITH_TIMEOUT(!found.isEmpty(), 10000);
    QTest::qWait(200);
    QCOMPARE(found.size(), 1);
    QCOMPARE(found.first().user.address, QStringLiteral("192.0.2.6:6346"));
    QCOMPARE(m_b->stat("selfDropped"), dropped + 3);
    b->stopFindSources(QStringLiteral("dl-self"));

    // a PUSH back to ourselves
    const int pushes = m_b->stat("pushesReceived");
    sendPush(b->indexOf(m_file), bPort, false);
    QTRY_VERIFY_WITH_TIMEOUT(m_b->stat("pushesReceived") > pushes, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(m_b->stat("selfDropped"), dropped + 4, 5000);

    // requests that name ourselves, through good pushes (B is firewalled)
    const QByteArray get = "GET /uri-res/N2R?urn:sha1:" + mx::hash::toBase32(m_file.hashes.sha1).toLatin1() +
                           " HTTP/1.1\r\nRange: bytes=0-999\r\nConnection: close\r\n";
    const auto answer = [&](const QByteArray &extra) -> QByteArray {
        Pusher p(get + extra + "\r\n", nullptr);
        sendPush(b->indexOf(m_file), p.port(), false);
        if (!QTest::qWaitFor([&] { return p.reply.contains("\r\n\r\n"); }, 10000)) return "no answer, GIV: " + p.giv.left(40);
        return p.reply.left(12);
    };
    QCOMPARE(answer("X-Node: 127.0.0.1:" + QByteArray::number(bPort) + "\r\n"), QByteArray("HTTP/1.1 403"));
    QCOMPARE(answer("X-FW-Node-Info: " + myGuid.toHex() + ";fwt/1;192.0.2.7:6346\r\n"), QByteArray("HTTP/1.1 403"));
    QCOMPARE(answer("X-Node: 192.0.2.9:6346\r\n"), QByteArray("HTTP/1.1 206"));
    QCOMPARE(answer("X-FW-Node-Info: " + other.toHex() + "\r\n"), QByteArray("HTTP/1.1 206"));

    // a GIV with our own GUID (we never asked ourselves for one)
    const int before = m_b->stat("selfDropped");
    QTcpSocket giv;
    giv.connectToHost(QHostAddress::LocalHost, bPort);
    QVERIFY(giv.waitForConnected(5000));
    giv.write("GIV 1:" + myGuid.toHex() + "/self.bin\n\n");
    QTRY_COMPARE_WITH_TIMEOUT(m_b->stat("selfDropped"), before + 1, 5000);
}

#include "tst_gnutella_share.moc"

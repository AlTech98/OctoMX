// SPDX-License-Identifier: GPL-3.0-or-later
// glue-3: Gnutella upload queue control over loopback HTTP (queued requests are Queued upload rows
// that survive the client's reconnects, priority reorders the queue, "Start Transfer" grants the
// slot at the next poll, cancel drops the entry and refuses the client for a while) and the
// bandwidth accounting of the HTTP upload (headers = protocol, body = payload).
#include "gnut_plugin_impl.h"
#include "test_support.h"

#include "core/rate_limiter.h"
#include "mxhash/encoding.h"
#include "../slots_timeline.h"   // [rev-slots-615]

#include <QtCore/QTemporaryDir>
#include <QtCore/QTimer>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QtTest>

#include <functional>
#include <memory>
#include <vector>

using namespace mx::gnut;
using namespace gnuttest;

namespace {

struct Client {
    QTcpSocket s;
    bool open(quint16 port)
    {
        s.connectToHost(QHostAddress::LocalHost, port);
        QElapsedTimer t;   // the server runs in this thread: keep the event loop going
        t.start();
        while (s.state() != QAbstractSocket::ConnectedState && t.elapsed() < 5000) QTest::qWait(10);
        return s.state() == QAbstractSocket::ConnectedState;
    }
    // one request, returns the response head (and reads `bodyLen` bytes of body if 2xx)
    QByteArray get(const QByteArray &sha1, qint64 from, qint64 to, const QByteArray &xQueued = QByteArray())
    {
        QByteArray req = "GET /uri-res/N2R?urn:sha1:" + mx::hash::toBase32(sha1).toLatin1() + " HTTP/1.1\r\n"
                         "Host: 127.0.0.1\r\nUser-Agent: glue3-test/1.0\r\nX-Queue: 1.0\r\nConnection: Keep-Alive\r\n"
                         "Range: bytes=" + QByteArray::number(from) + "-" + QByteArray::number(to) + "\r\n";
        if (!xQueued.isEmpty()) req += "X-Queued: ID=" + xQueued + "\r\n";
        req += "\r\n";
        s.write(req);
        QByteArray resp;
        QElapsedTimer t;
        t.start();
        while (!resp.contains("\r\n\r\n") && t.elapsed() < 10000) {
            QTest::qWait(10);
            resp += s.readAll();
            if (s.state() != QAbstractSocket::ConnectedState && !s.bytesAvailable()) break;
        }
        const int end = int(resp.indexOf("\r\n\r\n"));
        if (end < 0) return resp;
        QByteArray head = resp.left(end + 4);
        QByteArray body = resp.mid(end + 4);
        if (head.startsWith("HTTP/1.1 2")) {
            const qint64 want = to - from + 1;
            while (body.size() < want && t.elapsed() < 10000) {
                QTest::qWait(10);
                body += s.readAll();
            }
        }
        return head;
    }
    static QByteArray header(const QByteArray &head, const QByteArray &name)
    {
        for (const QByteArray &l : head.split('\n'))
            if (l.toLower().startsWith(name.toLower() + ':')) return l.mid(name.size() + 1).trimmed();
        return QByteArray();
    }
    static QByteArray parqId(const QByteArray &head)
    {
        const QByteArray v = header(head, "X-Queued");
        const int i = int(v.indexOf("ID="));
        return i < 0 ? QByteArray() : v.mid(i + 3).split(';').first().trimmed();
    }
};

} // namespace

class TstGnutellaGlue3 : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { mx::registerMetaTypes(); }
    void queueControlAndAccounting();
    void uploadObeysSharedLimit();   // [bw-1]
    void limitedUploadAsksInSteps();   // [wine-1]
    void uploadsShareTheLimit_data();  // [slots-615]
    void uploadsShareTheLimit();
    void revShares_data();   // [rev-slots-615] the reviewer's rows (MX_REV_SLOTS=1)
    void revShares();
    void revJoinLeave();
    void revSlowReader_data();
    void revSlowReader();
    void revExemptBeside();
    void revLimitChanges();
    void revStopStart();
};

void TstGnutellaGlue3::queueControlAndAccounting()
{
    QTemporaryDir dir(QDir::currentPath() + QStringLiteral("/gnut-glue3-XXXXXX"));
    QVERIFY(dir.isValid());
    MemSettings settings;
    FileLibrary lib;
    mx::CoreRateLimiter limiter(nullptr);
    settings.setValue(QStringLiteral("gnutella/enabled"), true);
    settings.setValue(QStringLiteral("gnutella/port"), 0);
    settings.setValue(QStringLiteral("gnutella/bootstrapHosts"), QStringList{QStringLiteral("127.0.0.1:1")});
    settings.setValue(QStringLiteral("gnutella/autoBootstrap"), false);
    settings.setValue(QStringLiteral("gnutella/uploadSlots"), 1);
    settings.setValue(QStringLiteral("gnutella/uploadQueuePollSec"), 2);
    settings.setValue(QStringLiteral("connection/firewalled"), QStringLiteral("open"));
    const QByteArray d1 = makeTestData(400000, 21), d2 = makeTestData(300000, 22);
    QVERIFY(writeFile(dir.filePath(QStringLiteral("share/one.bin")), d1));
    QVERIFY(writeFile(dir.filePath(QStringLiteral("share/two.bin")), d2));
    const mx::SharedFile f1 = lib.addFile(dir.filePath(QStringLiteral("share/one.bin")));
    const mx::SharedFile f2 = lib.addFile(dir.filePath(QStringLiteral("share/two.bin")));
    auto *plugin = new GnutellaPlugin;
    QHash<QString, mx::TransferInfo> rows;
    QStringList finished;
    connect(plugin, &mx::NetworkPlugin::uploadChanged, this, [&](const mx::TransferInfo &t) { rows.insert(t.id, t); });
    connect(plugin, &mx::NetworkPlugin::uploadFinished, this, [&](const QString &id) { finished << id; });
    plugin->init(makeContext(&settings, &lib, &limiter, dir.filePath(QStringLiteral("profile"))));
    plugin->start();
    plugin->setSharedFiles({f1, f2});
    QTRY_VERIFY_WITH_TIMEOUT(plugin->listenPort() != 0, 5000);
    const quint16 port = plugin->listenPort();
    auto rowFor = [&](const QString &name, mx::TransferState st) {
        for (const mx::TransferInfo &t : rows) if (t.name == name && t.state == st && !finished.contains(t.id)) return t;
        return mx::TransferInfo();
    };

    // the hog takes the only slot and keeps the connection
    Client hog;
    QVERIFY(hog.open(port));
    const QByteArray hh = hog.get(f1.hashes.sha1, 0, 9);
    QVERIFY2(hh.startsWith("HTTP/1.1 206"), hh.left(200).constData());
    // c2 (one.bin) and c3 (two.bin) are queued: rows in state Queued with their positions
    Client c2, c3;
    QVERIFY(c2.open(port) && c3.open(port));
    QByteArray h2 = c2.get(f1.hashes.sha1, 0, 99999);
    QVERIFY2(h2.startsWith("HTTP/1.1 503"), h2.constData());
    QByteArray h3 = c3.get(f2.hashes.sha1, 0, 99999);
    QVERIFY2(h3.startsWith("HTTP/1.1 503"), h3.constData());
    const QByteArray parq3 = Client::parqId(h3);
    QVERIFY(!parq3.isEmpty());
    QTRY_VERIFY(!rowFor(f1.name, mx::TransferState::Queued).id.isEmpty());
    QTRY_VERIFY(!rowFor(f2.name, mx::TransferState::Queued).id.isEmpty());
    const QString idX = rowFor(f1.name, mx::TransferState::Queued).id, idY = rowFor(f2.name, mx::TransferState::Queued).id;
    QCOMPARE(plugin->queuedUploadIds(), (QStringList{idX, idY}));
    QCOMPARE(rows.value(idX).queuePosition, 1);
    QCOMPARE(rows.value(idY).queuePosition, 2);

    // c3 hangs up and polls again later (PARQ): the same row, no "finished" in between
    c3.s.disconnectFromHost();
    QTest::qWait(300);
    QVERIFY(!finished.contains(idY));
    Client c3b;
    QVERIFY(c3b.open(port));
    h3 = c3b.get(f2.hashes.sha1, 0, 99999, parq3);
    QVERIFY(h3.startsWith("HTTP/1.1 503"));
    QCOMPARE(plugin->queuedUploadIds(), (QStringList{idX, idY}));
    QVERIFY(!finished.contains(idY));

    // priority: Y to the front
    QVERIFY(plugin->setUploadPriority(idY, 1));
    QCOMPARE(plugin->queuedUploadIds(), (QStringList{idY, idX}));
    QCOMPARE(rows.value(idY).queuePosition, 1);
    QCOMPARE(rows.value(idY).priority, 1);
    QCOMPARE(rows.value(idX).queuePosition, 2);
    QVERIFY(!plugin->setUploadPriority(QStringLiteral("nope"), 1));

    // "Start Transfer" on X: its next poll gets data although the hog still holds the only slot
    QVERIFY(plugin->startUploadNow(idX));
    h2 = c2.get(f1.hashes.sha1, 0, 99999);
    QVERIFY2(h2.startsWith("HTTP/1.1 206"), h2.constData());
    QTRY_COMPARE(rows.value(idX).state, mx::TransferState::Transferring);   // same row id
    QCOMPARE(plugin->queuedUploadIds(), QStringList{idY});
    QVERIFY(!plugin->startUploadNow(QStringLiteral("nope")));

    // cancel Y: the row goes away and the client is refused for a while
    plugin->cancelUpload(idY);
    QTRY_VERIFY(finished.contains(idY));
    QVERIFY(plugin->queuedUploadIds().isEmpty());
    Client c3c;
    QVERIFY(c3c.open(port));
    h3 = c3c.get(f2.hashes.sha1, 0, 99999);
    QVERIFY2(h3.startsWith("HTTP/1.1 503") && !h3.contains("X-Queued"), h3.constData());
    QVERIFY(plugin->queuedUploadIds().isEmpty());

    // accounting: bodies are payload (10 + 100000 bytes), headers are protocol on top
    const qint64 payUp = limiter.payloadTotal(mx::RateLimiter::Up, mx::Net::Gnutella);
    const qint64 wireUp = limiter.total(mx::RateLimiter::Up, mx::Net::Gnutella);
    QCOMPARE(payUp, qint64(10 + 100000));
    QVERIFY2(wireUp > payUp + 4 * 100 && wireUp < payUp + 20000, qPrintable(QString::number(wireUp)));
    QVERIFY(limiter.total(mx::RateLimiter::Down, mx::Net::Gnutella) > 5 * 100);   // the requests
    QCOMPARE(limiter.payloadTotal(mx::RateLimiter::Down, mx::Net::Gnutella), qint64(0));
    qInfo() << "gnutella upload payload" << payUp << "wire" << wireUp << "requests in"
            << limiter.total(mx::RateLimiter::Down, mx::Net::Gnutella);
    plugin->stop();
    delete plugin;
}

// [bw-1] an HTTP upload over loopback with the core's shared limiter: the upload limit holds,
// loopback (a LAN peer) is exempt unless bandwidth/limitLan, unlimited is unlimited, a change
// applies to the running upload
void TstGnutellaGlue3::uploadObeysSharedLimit()
{
    QTemporaryDir dir(QDir::currentPath() + QStringLiteral("/gnut-bw1-XXXXXX"));
    QVERIFY(dir.isValid());
    MemSettings settings;
    FileLibrary lib;
    mx::CoreRateLimiter limiter(nullptr);
    settings.setValue(QStringLiteral("gnutella/enabled"), true);
    settings.setValue(QStringLiteral("gnutella/port"), 0);
    settings.setValue(QStringLiteral("gnutella/bootstrapHosts"), QStringList{QStringLiteral("127.0.0.1:1")});
    settings.setValue(QStringLiteral("gnutella/autoBootstrap"), false);
    settings.setValue(QStringLiteral("gnutella/uploadSlots"), 4);
    settings.setValue(QStringLiteral("connection/firewalled"), QStringLiteral("open"));
    const QByteArray d = makeTestData(8 * 1024 * 1024, 31);
    QVERIFY(writeFile(dir.filePath(QStringLiteral("share/big.bin")), d));
    const mx::SharedFile f = lib.addFile(dir.filePath(QStringLiteral("share/big.bin")));
    auto *plugin = new GnutellaPlugin;
    plugin->init(makeContext(&settings, &lib, &limiter, dir.filePath(QStringLiteral("profile"))));
    plugin->start();
    plugin->setSharedFiles({f});
    QTRY_VERIFY_WITH_TIMEOUT(plugin->listenPort() != 0, 5000);
    const quint16 port = plugin->listenPort();
    // receive `len` bytes from `from`; returns the milliseconds from the request to the last byte
    auto fetch = [&](qint64 from, qint64 len, int maxMs, qint64 *got) -> qint64 {
        QTcpSocket s;
        s.connectToHost(QHostAddress::LocalHost, port);
        if (!s.waitForConnected(5000)) return -1;
        QElapsedTimer t;
        t.start();
        s.write("GET /uri-res/N2R?urn:sha1:" + mx::hash::toBase32(f.hashes.sha1).toLatin1() +
                " HTTP/1.1\r\nHost: 127.0.0.1\r\nUser-Agent: bw1-test/1.0\r\nRange: bytes=" + QByteArray::number(from) + "-" +
                QByteArray::number(from + len - 1) + "\r\n\r\n");
        QByteArray buf;
        bool head = false;
        while (t.elapsed() < maxMs && buf.size() < len) {
            QTest::qWait(2);
            buf += s.readAll();
            if (!head) {
                const int e = int(buf.indexOf("\r\n\r\n"));
                if (e < 0) continue;
                if (!buf.startsWith("HTTP/1.1 2")) return -2;
                buf = buf.mid(e + 4);
                head = true;
            }
        }
        *got = buf.size();
        return t.elapsed();
    };
    // a token bucket moves at most rate * time + one second's burst, and close to rate * time
    auto check = [](const char *what, qint64 bytes, qint64 ms, int rate) {
        const double secs = ms / 1000.0;
        qInfo("%s: %lld bytes in %lld ms = %.0f B/s, limit %d B/s, at most %.0f bytes (rate x time + 1 s burst)", what, bytes, ms,
              bytes / secs, rate, rate * secs + rate);
        return bytes <= rate * secs + rate * 1.05 && bytes >= rate * secs * 0.8;
    };
    qint64 got = 0;
    // 1. 200 KB/s upload limit, loopback limited too ("Apply limits to LAN peers")
    limiter.setLimits(0, 200 * 1024);
    limiter.setLimitLan(true);
    qint64 ms = fetch(0, 1200 * 1024, 20000, &got);
    QCOMPARE(got, qint64(1200 * 1024));
    QVERIFY(check("gnutella upload, limit 200 KB/s", got, ms, 200 * 1024));
    QVERIFY(limiter.chargedTotal(mx::RateLimiter::Up) >= 1200 * 1024);
    // 2. LAN peers exempt (the default): loopback runs at full speed and is not charged
    limiter.setLimitLan(false);
    const qint64 chargedBefore = limiter.chargedTotal(mx::RateLimiter::Up);
    ms = fetch(1024 * 1024, 3 * 1024 * 1024, 15000, &got);
    qInfo("gnutella upload to a LAN peer, limit 200 KB/s, LAN exempt: %lld bytes in %lld ms", got, ms);
    QCOMPARE(got, qint64(3 * 1024 * 1024));
    QVERIFY2(ms < 1500, qPrintable(QString::number(ms)));
    QVERIFY(limiter.chargedTotal(mx::RateLimiter::Up) - chargedBefore < 64 * 1024);   // headers only
    QVERIFY(limiter.exemptTotal(mx::RateLimiter::Up) >= 3 * 1024 * 1024);
    // 3. unlimited really is
    limiter.setLimitLan(true);
    limiter.setLimits(0, 0);
    ms = fetch(4 * 1024 * 1024, 3 * 1024 * 1024, 15000, &got);
    qInfo("gnutella upload unlimited: %lld bytes in %lld ms", got, ms);
    QCOMPARE(got, qint64(3 * 1024 * 1024));
    QVERIFY2(ms < 1500, qPrintable(QString::number(ms)));
    // 4. a change applies to a running upload: 100 KB/s, after 2 s 400 KB/s. 1.5 MB: ~200 KB (+ burst)
    // in the first 2 s, the rest at 400 KB/s, about 5.5 s in all (at 100 KB/s only: ~15 s)
    limiter.setLimits(0, 100 * 1024);
    QTimer::singleShot(2000, this, [&limiter] { limiter.setLimits(0, 400 * 1024); });
    ms = fetch(0, 1536 * 1024, 20000, &got);
    qInfo("gnutella upload 100 -> 400 KB/s after 2 s: %lld bytes in %lld ms", got, ms);
    QCOMPARE(got, qint64(1536 * 1024));
    QVERIFY2(ms > 4000 && ms < 7500, qPrintable(QString::number(ms)));
    plugin->stop();
    delete plugin;
}

// [wine-1] the limiter's asks of the Gnutella uploads, counted
class AskCountingLimiter : public mx::CoreRateLimiter {
public:
    AskCountingLimiter() : mx::CoreRateLimiter(nullptr) {}
    qint64 acquireFor(Dir d, mx::Net net, qint64 bytes) override
    {
        if (d == Up && net == mx::Net::Gnutella) ++upAsks;
        return mx::CoreRateLimiter::acquireFor(d, net, bytes);
    }
    // [rev-slots-615] only this address is a LAN peer (an exempt upload beside limited ones)
    bool exempt(const QHostAddress &peer) const override
    {
        if (!exemptOnly.isNull()) return peer.isEqual(exemptOnly, QHostAddress::ConvertV4MappedToIPv4);
        return mx::CoreRateLimiter::exempt(peer);
    }
    QHostAddress exemptOnly;
    qint64 upAsks = 0;
};

// [wine-1] a limited upload asks the limiter and writes in steps of its pump timer (25 to 50 ms), not
// again for every write it made: each write came back as bytesWritten, asked at once, got the few
// bytes refilled meanwhile and wrote them (about 5,000 writes of 20 to 90 bytes a second, on every
// system; on Windows the flood of socket messages also held back every timer of the thread). A limit
// switched off while the pump timer waits lets the rest go at full speed, to the last byte.
void TstGnutellaGlue3::limitedUploadAsksInSteps()
{
    QTemporaryDir dir(QDir::currentPath() + QStringLiteral("/gnut-steps-XXXXXX"));
    QVERIFY(dir.isValid());
    MemSettings settings;
    FileLibrary lib;
    AskCountingLimiter limiter;
    settings.setValue(QStringLiteral("gnutella/enabled"), true);
    settings.setValue(QStringLiteral("gnutella/port"), 0);
    settings.setValue(QStringLiteral("gnutella/bootstrapHosts"), QStringList{QStringLiteral("127.0.0.1:1")});
    settings.setValue(QStringLiteral("gnutella/autoBootstrap"), false);
    settings.setValue(QStringLiteral("gnutella/uploadSlots"), 4);
    settings.setValue(QStringLiteral("connection/firewalled"), QStringLiteral("open"));
    const QByteArray d = makeTestData(2 * 1024 * 1024, 37);
    QVERIFY(writeFile(dir.filePath(QStringLiteral("share/steps.bin")), d));
    const mx::SharedFile f = lib.addFile(dir.filePath(QStringLiteral("share/steps.bin")));
    auto *plugin = new GnutellaPlugin;
    plugin->init(makeContext(&settings, &lib, &limiter, dir.filePath(QStringLiteral("profile"))));
    plugin->start();
    plugin->setSharedFiles({f});
    QTRY_VERIFY_WITH_TIMEOUT(plugin->listenPort() != 0, 5000);
    limiter.setLimitLan(true);
    limiter.setLimits(0, 100 * 1024);
    QTcpSocket s;
    s.connectToHost(QHostAddress::LocalHost, plugin->listenPort());
    QVERIFY(s.waitForConnected(5000));
    const qint64 len = 1024 * 1024;
    s.write("GET /uri-res/N2R?urn:sha1:" + mx::hash::toBase32(f.hashes.sha1).toLatin1() +
            " HTTP/1.1\r\nHost: 127.0.0.1\r\nUser-Agent: steps-test/1.0\r\nRange: bytes=0-" + QByteArray::number(len - 1) + "\r\n\r\n");
    QElapsedTimer t;
    t.start();
    QByteArray buf;
    bool head = false, off = false;
    qint64 asksLimited = -1, msLimited = 0, bytesLimited = 0;
    while (t.elapsed() < 20000 && buf.size() < len) {
        QTest::qWait(2);
        buf += s.readAll();
        if (!head) {
            const int e = int(buf.indexOf("\r\n\r\n"));
            if (e < 0) continue;
            QVERIFY2(buf.startsWith("HTTP/1.1 2"), buf.left(e).constData());
            buf = buf.mid(e + 4);
            head = true;
            limiter.upAsks = 0;
            t.restart();
        }
        if (!off && t.elapsed() >= 2000) {   // two seconds limited, then the limit goes while the pump waits
            asksLimited = limiter.upAsks;
            msLimited = t.elapsed();
            bytesLimited = buf.size() + s.bytesAvailable();
            limiter.setLimits(0, 0);
            off = true;
        }
    }
    qInfo("limited upload: %lld asks of the limiter in %lld ms (%.0f a second), %lld bytes; all %lld bytes in %lld ms",
          asksLimited, msLimited, asksLimited * 1000.0 / qMax<qint64>(1, msLimited), bytesLimited, qint64(buf.size()), qint64(t.elapsed()));
    QVERIFY(off);
    QCOMPARE(qint64(buf.size()), len);
    QVERIFY(buf == d.left(int(len)));
    // 100 KB/s for two seconds (plus the bucket's 100 ms): never far above
    QVERIFY2(bytesLimited < 100 * 1024 * 2.4, qPrintable(QString::number(bytesLimited)));
    // the pump timer's pace: 25 ms steps are 40 a second (the bound of Soulseek's f03 test: 150); the
    // loop asked about 5,000 times a second
    QVERIFY2(asksLimited * 1000 / qMax<qint64>(1, msLimited) < 150, qPrintable(QString::number(asksLimited)));
    // the rest at full speed once the limit is off (it waited at most one pump step)
    QVERIFY2(t.elapsed() - msLimited < 1500, qPrintable(QString::number(t.elapsed() - msLimited)));
    plugin->stop();
    delete plugin;
}

// [slots-615] several Gnutella uploads under the core's limiter, each to a client that reads at once. Every upload had a
// pump timer of its own with the same period (25 ms after a partial grant): the one whose timer came first took the
// tokens every time (three uploads at 300 KB/s: 299, 1 and 0 KiB/s; four at 64 KB/s: one at a time for seconds, the
// others at 0 to 3 KiB/s). Checked over 3 s: no upload under 0.4 of another (the fault gave 0.00 to 0.03), none starved for 2 s or more (less than a
// tenth of an even share in every 250 ms), the total close to the limit, a few asks of the limiter a second per upload
void TstGnutellaGlue3::uploadsShareTheLimit_data()
{
    QTest::addColumn<int>("uploads");
    QTest::addColumn<int>("kbs");
    QTest::newRow("3 at 300 KB/s") << 3 << 300;
    QTest::newRow("4 at 64 KB/s") << 4 << 64;
}

void TstGnutellaGlue3::uploadsShareTheLimit()
{
    QFETCH(int, uploads);
    QFETCH(int, kbs);
    constexpr int kBucketMs = 250, kWindowMs = 3000;
    QTemporaryDir dir(QDir::currentPath() + QStringLiteral("/gnut-shares-XXXXXX"));
    QVERIFY(dir.isValid());
    MemSettings settings;
    FileLibrary lib;
    AskCountingLimiter limiter;
    settings.setValue(QStringLiteral("gnutella/enabled"), true);
    settings.setValue(QStringLiteral("gnutella/port"), 0);
    settings.setValue(QStringLiteral("gnutella/bootstrapHosts"), QStringList{QStringLiteral("127.0.0.1:1")});
    settings.setValue(QStringLiteral("gnutella/autoBootstrap"), false);
    settings.setValue(QStringLiteral("gnutella/uploadSlots"), 4);
    settings.setValue(QStringLiteral("connection/firewalled"), QStringLiteral("open"));
    const qint64 size = 8 * 1024 * 1024;
    QVERIFY(writeFile(dir.filePath(QStringLiteral("share/shares.bin")), makeTestData(size, 41)));
    const mx::SharedFile f = lib.addFile(dir.filePath(QStringLiteral("share/shares.bin")));
    auto *plugin = new GnutellaPlugin;
    plugin->init(makeContext(&settings, &lib, &limiter, dir.filePath(QStringLiteral("profile"))));
    plugin->start();
    plugin->setSharedFiles({f});
    QTRY_VERIFY_WITH_TIMEOUT(plugin->listenPort() != 0, 5000);
    limiter.setLimitLan(true);
    limiter.setLimits(0, kbs * 1024);
    std::vector<std::unique_ptr<QTcpSocket>> socks;
    QList<qint64> got(uploads, 0);
    QList<bool> head(uploads, false);
    for (int i = 0; i < uploads; ++i) {
        socks.push_back(std::make_unique<QTcpSocket>());
        QTcpSocket *s = socks.back().get();
        QObject::connect(s, &QTcpSocket::readyRead, s, [&, s, i] {
            const QByteArray b = s->readAll();
            if (head[i]) { got[i] += b.size(); return; }
            const int e = int(b.indexOf("\r\n\r\n"));
            if (e >= 0) { head[i] = true; got[i] += b.size() - e - 4; }
        });
        s->connectToHost(QHostAddress::LocalHost, plugin->listenPort());
        QVERIFY(s->waitForConnected(5000));
        s->write("GET /uri-res/N2R?urn:sha1:" + mx::hash::toBase32(f.hashes.sha1).toLatin1() +
                 " HTTP/1.1\r\nHost: 127.0.0.1\r\nUser-Agent: shares-test/1.0\r\nRange: bytes=0-" + QByteArray::number(size - 1) + "\r\n\r\n");
    }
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
    QList<qint64> last = got, sum(uploads, 0);
    QList<QList<qint64>> buckets(uploads);
    const qint64 a0 = limiter.upAsks;
    QElapsedTimer t;
    t.start();
    spinFor(kWindowMs, [&] {
        for (int i = 0; i < uploads; ++i) { buckets[i] << got[i] - last[i]; sum[i] += got[i] - last[i]; last[i] = got[i]; }
    }, kBucketMs);
    const double secs = double(t.elapsed()) / 1000.0;
    const double limit = kbs * 1024.0, floor = limit / uploads * kBucketMs / 1000.0 / 10.0;
    qint64 lo = LLONG_MAX, hi = 0, total = 0, starved = 0;
    QStringList each;
    for (int i = 0; i < uploads; ++i) {
        QStringList perSec;
        for (qsizetype b = 0; b + 4 <= buckets[i].size(); b += 4)
            perSec << QString::number(double(buckets[i][b] + buckets[i][b + 1] + buckets[i][b + 2] + buckets[i][b + 3]) / 1024, 'f', 0);
        qInfo("  %d Gnutella uploads at %d KB/s, upload %d, KiB per second: %s", uploads, kbs, i + 1, qPrintable(perSec.join(QLatin1Char(' '))));
        qint64 run = 0;
        for (qint64 n : buckets[i]) { run = double(n) >= floor ? 0 : run + kBucketMs; starved = qMax(starved, run); }
        lo = qMin(lo, sum[i]);
        hi = qMax(hi, sum[i]);
        total += sum[i];
        each << QString::number(double(sum[i]) / 1024 / secs, 'f', 0);
    }
    const double ratio = hi > 0 ? double(lo) / double(hi) : 0.0, asks = double(limiter.upAsks - a0) / secs;
    qInfo("%d Gnutella uploads at %d KB/s: KiB/s each [%s], total %.0f KiB/s of %d, smallest/largest %.2f, longest starved %lld ms, "
          "limiter asks/s %.0f", uploads, kbs, qPrintable(each.join(QLatin1Char(' '))), double(total) / 1024 / secs, kbs, ratio, starved, asks);
    for (auto &s : socks) s->abort();
    plugin->stop();
    delete plugin;
    QStringList bad;
    if (ratio < 0.4) bad << QStringLiteral("one upload starves the others");
    if (starved >= 2000) bad << QStringLiteral("an upload starved for %1 ms").arg(starved);
    if (double(total) / secs < 0.8 * limit) bad << QStringLiteral("total under the limit");   // [flaky-2] loose: a loaded machine
    if (double(total) / secs > 1.15 * limit) bad << QStringLiteral("total over the limit");
    if (asks > 100.0 * uploads) bad << QStringLiteral("the limiter is asked too often");
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; "))));
}

// ============================================================================================================
// [rev-slots-615] The reviewer's rows: several Gnutella uploads under the core's limiter, each to a downloader that asks
// range after range on one keep-alive connection (4 MiB each), measured in 50 ms buckets, printed second by second with
// a summary line (REV ...). Off unless MX_REV_SLOTS is set.
namespace {
struct GReader : public QObject {
    QTcpSocket sock;
    QByteArray sha1, head;
    qint64 size = 0, pos = 0, bodyLeft = 0, got = 0, slowBps = 0, allowance = 0;
    bool inHead = false;
    QHostAddress from;
    QTimer slowTick;
    GReader(const QByteArray &s, qint64 sz, qint64 start) : sha1(s), size(sz), pos(start)
    {
        connect(&sock, &QTcpSocket::readyRead, this, &GReader::take);
        connect(&slowTick, &QTimer::timeout, this, [this] { allowance = qMin(allowance + slowBps / 20, slowBps / 10); take(); });
    }
    bool open(quint16 port)
    {
        if (!from.isNull() && !sock.bind(from, 0)) return false;
        if (slowBps > 0) sock.setReadBufferSize(4096);
        sock.connectToHost(QHostAddress::LocalHost, port);
        if (!sock.waitForConnected(5000)) return false;
        if (slowBps > 0) { sock.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 16384); slowTick.start(50); }
        ask();
        return true;
    }
    void ask()
    {
        if (pos >= size) pos = 0;
        const qint64 e = qMin(size, pos + 4 * 1024 * 1024) - 1;
        sock.write("GET /uri-res/N2R?urn:sha1:" + mx::hash::toBase32(sha1).toLatin1() + " HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                   "User-Agent: rev-test/1.0\r\nConnection: Keep-Alive\r\nRange: bytes=" + QByteArray::number(pos) + "-" +
                   QByteArray::number(e) + "\r\n\r\n");
        bodyLeft = e - pos + 1;
        pos = e + 1;
        inHead = true;
        head.clear();
    }
    void take()
    {
        for (;;) {
            qint64 n = sock.bytesAvailable();
            if (slowBps > 0) n = qMin(n, allowance);
            if (n <= 0) return;
            if (inHead) {
                const QByteArray b = sock.read(qMin<qint64>(n, 1));   // byte by byte: the head is small
                if (slowBps > 0) allowance -= b.size();
                head += b;
                if (head.endsWith("\r\n\r\n")) {
                    inHead = false;
                    if (!head.startsWith("HTTP/1.1 2")) { qWarning("rev reader: %s", head.left(40).constData()); sock.abort(); return; }
                }
                continue;
            }
            const QByteArray b = sock.read(qMin(n, bodyLeft));
            if (slowBps > 0) allowance -= b.size();
            got += b.size();
            bodyLeft -= b.size();
            if (bodyLeft == 0) ask();
        }
    }
};

struct GNode {
    QTemporaryDir dir{QDir::currentPath() + QStringLiteral("/gnut-rev-XXXXXX")};
    MemSettings settings;
    FileLibrary lib;
    AskCountingLimiter limiter;
    GnutellaPlugin *plugin = nullptr;
    mx::SharedFile f;
    std::vector<std::unique_ptr<GReader>> readers;
    slotsrev::Timeline tl;
    bool up(int nSlots, qint64 size)
    {
        settings.setValue(QStringLiteral("gnutella/enabled"), true);
        settings.setValue(QStringLiteral("gnutella/port"), 0);
        settings.setValue(QStringLiteral("gnutella/bootstrapHosts"), QStringList{QStringLiteral("127.0.0.1:1")});
        settings.setValue(QStringLiteral("gnutella/autoBootstrap"), false);
        settings.setValue(QStringLiteral("gnutella/uploadSlots"), nSlots);
        settings.setValue(QStringLiteral("connection/firewalled"), QStringLiteral("open"));
        if (!writeFile(dir.filePath(QStringLiteral("share/rev.bin")), makeTestData(size, 43))) return false;
        f = lib.addFile(dir.filePath(QStringLiteral("share/rev.bin")));
        plugin = new GnutellaPlugin;
        plugin->init(makeContext(&settings, &lib, &limiter, dir.filePath(QStringLiteral("profile"))));
        plugin->start();
        plugin->setSharedFiles({f});
        return QTest::qWaitFor([&] { return plugin->listenPort() != 0; }, 5000);
    }
    ~GNode()
    {
        for (auto &r : readers) r->sock.abort();
        if (plugin) { plugin->stop(); delete plugin; }
    }
    bool add(qint64 slowBps = 0, const QHostAddress &from = QHostAddress())
    {
        readers.push_back(std::make_unique<GReader>(f.hashes.sha1, f.size, qint64(readers.size()) * 1300 * 1024 % f.size));
        readers.back()->slowBps = slowBps;
        readers.back()->from = from;
        return readers.back()->open(plugin->listenPort());
    }
    void run(int ms, QList<std::pair<int, std::function<void()>>> events = {})
    {
        slotsrev::run(tl, ms, 50, [this] { return int(readers.size()); }, [this](int i) { return readers[size_t(i)]->got; },
                      [this] { return limiter.upAsks; }, std::move(events));
    }
};
}

void TstGnutellaGlue3::revShares_data()
{
    QTest::addColumn<int>("uploads");
    QTest::addColumn<int>("kbs");
    for (int n : {2, 3, 4, 8})
        for (int kbs : {64, 300, 1024}) QTest::addRow("%d at %d KB/s", n, kbs) << n << kbs;
    QTest::newRow("2 at 10 MB/s") << 2 << 10240;
    QTest::newRow("3 at 10 MB/s") << 3 << 10240;
    QTest::newRow("1 unlimited") << 1 << 0;
    QTest::newRow("3 unlimited") << 3 << 0;
}

void TstGnutellaGlue3::revShares()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    QFETCH(int, uploads);
    QFETCH(int, kbs);
    GNode g;
    QVERIFY(g.up(uploads, 64LL * 1024 * 1024));
    g.limiter.setLimitLan(true);
    g.limiter.setLimits(0, kbs * 1024);
    for (int i = 0; i < uploads; ++i) QVERIFY(g.add());
    QTest::qWait(1500);
    g.run(8000);
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("gnutella %1 at %2 KB/s").arg(uploads).arg(kbs), g.tl, kbs * 1024.0);
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
    if (kbs > 0) QVERIFY2(s.total < 1.1 * kbs, "over the limit");
}

void TstGnutellaGlue3::revJoinLeave()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    GNode g;
    QVERIFY(g.up(4, 64LL * 1024 * 1024));
    g.limiter.setLimitLan(true);
    g.limiter.setLimits(0, 300 * 1024);
    for (int i = 0; i < 3; ++i) QVERIFY(g.add());
    QTest::qWait(1500);
    g.run(10000, {{3000, [&] { g.add(); }}, {5000, [&] { g.tl.markEnded(0); g.readers[0]->sock.abort(); }}});
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("gnutella join at 3 s, leave at 5 s, 300 KB/s"), g.tl, 300 * 1024.0);
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
}

void TstGnutellaGlue3::revSlowReader_data()
{
    QTest::addColumn<int>("ms");
    QTest::newRow("8 s") << 8000;
    QTest::newRow("40 s") << 40000;
}

void TstGnutellaGlue3::revSlowReader()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    QFETCH(int, ms);
    GNode g;
    QVERIFY(g.up(3, 64LL * 1024 * 1024));
    g.limiter.setLimitLan(true);
    g.limiter.setLimits(0, 300 * 1024);
    QVERIFY(g.add(20 * 1024));
    for (int i = 0; i < 2; ++i) QVERIFY(g.add());
    QTest::qWait(5000);
    const qint64 c0 = g.limiter.chargedTotal(mx::RateLimiter::Up);
    g.run(ms);
    qInfo("REV gnutella slow reader: the limiter charged %.1f KiB/s in the run", double(g.limiter.chargedTotal(mx::RateLimiter::Up) - c0) / 1024 / g.tl.secs);
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("gnutella 3 at 300 KB/s, #1 reads 20 KiB/s"), g.tl, 300 * 1024.0);
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
}

void TstGnutellaGlue3::revExemptBeside()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    GNode g;
    QVERIFY(g.up(4, 64LL * 1024 * 1024));
    g.limiter.setLimitLan(false);
    g.limiter.exemptOnly = QHostAddress(QStringLiteral("127.0.0.2"));
    g.limiter.setLimits(0, 300 * 1024);
    for (int i = 0; i < 3; ++i) QVERIFY(g.add());
    QVERIFY(g.add(0, QHostAddress(QStringLiteral("127.0.0.2"))));
    QTest::qWait(1500);
    g.run(8000);
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("gnutella 3 limited at 300 KB/s + #4 exempt"), g.tl, 300 * 1024.0);
    qInfo("REV gnutella exempt: the limited ones %.1f KiB/s of 300, the exempt one %.1f KiB/s", s.avg[0] + s.avg[1] + s.avg[2], s.avg[3]);
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
}

void TstGnutellaGlue3::revLimitChanges()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    GNode g;
    QVERIFY(g.up(3, 64LL * 1024 * 1024));
    g.limiter.setLimitLan(true);
    g.limiter.setLimits(0, 64 * 1024);
    for (int i = 0; i < 3; ++i) QVERIFY(g.add());
    QTest::qWait(1500);
    g.run(10000, {{2000, [&] { g.limiter.setLimits(0, 0); }}, {4000, [&] { g.limiter.setLimits(0, 300 * 1024); }},
                  {6000, [&] { g.limiter.setLimits(0, 16 * 1024); }}, {8000, [&] { g.limiter.setLimits(0, 300 * 1024); }}});
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("gnutella limit 64, off, 300, 16, 300"), g.tl, 0);
    QStringList phases;
    for (int ph = 0; ph < 5; ++ph) {
        qint64 n = 0;
        for (const QList<qint64> &b : g.tl.b)
            for (int k = ph * 40 + 4; k < (ph + 1) * 40 && k < b.size(); ++k) n += qMax<qint64>(0, b[k]);
        phases << QString::number(double(n) / 1024 / 1.8, 'f', 0);
    }
    qInfo("REV gnutella limit phases 64/off/300/16/300 KB/s gave %s KiB/s in all", qPrintable(phases.join(QLatin1Char('/'))));
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
}

// the network off and on again while uploads are held back, then new downloaders
void TstGnutellaGlue3::revStopStart()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    GNode g;
    QVERIFY(g.up(3, 64LL * 1024 * 1024));
    g.limiter.setLimitLan(true);
    g.limiter.setLimits(0, 64 * 1024);
    for (int i = 0; i < 3; ++i) QVERIFY(g.add());
    QTest::qWait(1000);
    g.plugin->stop();
    QTest::qWait(300);
    g.plugin->start();
    g.plugin->setSharedFiles({g.f});
    QVERIFY(QTest::qWaitFor([&] { return g.plugin->listenPort() != 0; }, 5000));
    for (auto &r : g.readers) r->sock.abort();
    g.readers.clear();
    for (int i = 0; i < 3; ++i) QVERIFY(g.add());
    QTest::qWait(1500);
    g.run(6000);
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("gnutella after off/on, 3 at 64 KB/s"), g.tl, 64 * 1024.0);
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
    QVERIFY2(s.total > 0.5 * 64, "nearly nothing after off/on");
}

QTEST_MAIN(TstGnutellaGlue3)
#include "tst_gnutella_glue3.moc"

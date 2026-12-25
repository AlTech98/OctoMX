// SPDX-License-Identifier: GPL-3.0-or-later
// glue-3: eD2k upload queue control over loopback (queued clients reported as Queued upload rows,
// priority reorders the queue, "Start Transfer" forces a slot, cancel drops a client) and the
// bandwidth accounting of eD2k TCP traffic (wire + payload) through the real core RateLimiter.
#include "ed2k_connection.h"
#include "ed2k_core.h"
#include "ed2k_io.h"
#include "ed2k_opcodes.h"
#include "ed2k_plugin_impl.h"
#include "ed2k_tags.h"
#include "ed2k_upload.h"
#include "ed2k_util.h"
#include "test_support.h"

#include "core/rate_limiter.h"
#include "../slots_timeline.h"   // [rev-slots-615]

#include <QtCore/QElapsedTimer>
#include <QtCore/QEventLoop>
#include <QtCore/QRandomGenerator>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTimer>
#include <QtNetwork/QTcpServer>
#include <QtTest/QtTest>

#include <algorithm>
#include <functional>
#include <memory>
#include <vector>

using namespace mx::ed2k;

namespace {

// [wine-2] the core limiter, counting how often a download asks it
// [flaky-2] and, for eD2k in each direction, what it granted over the time it was asked: the bucket holds
// kSliceMs (100 ms) of the limit, so a gap between two asks counts for at most that much. A gap is time the
// program did not ask: a machine that does not run it (under load: the upload measured 121 KB/s of 200), or
// one long piece of work on this thread
// [flaky-3] and the asks it answered with less than was asked for: bytes were waiting that it held back. Such an
// ask is given what the bucket gathered since the ask before (the one before took all or left some), so over
// these asks the limiter must give the limit; an ask given all it asked for was not held back by the limiter,
// whatever the limit (the supply was below it then)
class DownAskCountingLimiter : public mx::CoreRateLimiter {
public:
    DownAskCountingLimiter() : mx::CoreRateLimiter(nullptr) { m_clock.start(); }
    qint64 acquireFor(Dir d, mx::Net net, qint64 bytes) override
    {
        if (d == Down && net == mx::Net::ED2K) ++downAsks;
        if (d == Up && net == mx::Net::ED2K) ++upAsks;   // [slots-615]
        const qint64 n = mx::CoreRateLimiter::acquireFor(d, net, bytes);
        if (net == mx::Net::ED2K) {
            Asked &a = asked[d == Up ? 1 : 0];
            const qint64 now = m_clock.elapsed();
            if (a.lastMs >= 0) {
                const qint64 covered = qMin<qint64>(now - a.lastMs, kSliceMs);
                a.coveredMs += covered;
                a.gapsMs.append(now - a.lastMs);
                if (n < bytes) { a.heldMs += covered; a.heldGranted += n; }
            }
            a.lastMs = now;
            a.granted += n;
        }
        return n;
    }
    // [rev-slots-615] only this address is a LAN peer (an exempt upload beside limited ones)
    bool exempt(const QHostAddress &peer) const override
    {
        if (!exemptOnly.isNull()) return peer.isEqual(exemptOnly, QHostAddress::ConvertV4MappedToIPv4);
        return mx::CoreRateLimiter::exempt(peer);
    }
    QHostAddress exemptOnly;
    qint64 downAsks = 0;
    qint64 upAsks = 0;   // [slots-615]
    struct Asked {
        qint64 lastMs = -1, coveredMs = 0, granted = 0;
        qint64 heldMs = 0, heldGranted = 0;   // [flaky-3] the asks that left bytes waiting
        QList<qint64> gapsMs;
    };
    Asked asked[2];   // Down, Up
private:
    QElapsedTimer m_clock;
};

struct Node {
    mxtest::MemSettings settings;
    mxtest::FileLibrary lib;
    DownAskCountingLimiter limiter;
    QTemporaryDir dir;
    Ed2kPlugin *plugin = nullptr;
    QHash<QString, mx::TransferInfo> rows;   // upload id → last report
    QStringList finished;
    explicit Node(int nSlots = 3)
    {
        settings.setValue(QStringLiteral("ed2k/tcpPort"), 0);
        settings.setValue(QStringLiteral("ed2k/udpPort"), 0);
        settings.setValue(QStringLiteral("ed2k/autoConnect"), false);
        settings.setValue(QStringLiteral("ed2k/autoUpdateServerList"), false);
        settings.setValue(QStringLiteral("ed2k/udpPing"), false);
        settings.setValue(QStringLiteral("ed2k/udpSearch"), false);
        settings.setValue(QStringLiteral("ed2k/udpSources"), false);
        settings.setValue(QStringLiteral("ed2k/allowLan"), true);
        settings.setValue(QStringLiteral("ed2k/uploadSlots"), nSlots);
        settings.setValue(QStringLiteral("ed2k/obfuscation"), true);
        plugin = new Ed2kPlugin();
        QObject::connect(plugin, &mx::NetworkPlugin::uploadChanged, plugin, [this](const mx::TransferInfo &t) { rows.insert(t.id, t); });
        QObject::connect(plugin, &mx::NetworkPlugin::uploadFinished, plugin, [this](const QString &id) { finished << id; });
        plugin->init(mxtest::makeContext(&settings, &lib, &limiter, dir.path()));
        plugin->start();
    }
    ~Node() { plugin->stop(); delete plugin; }
    QString uri() const
    {
        return QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=3")
            .arg(plugin->core()->tcpPort())
            .arg(QString::fromLatin1(plugin->core()->userHash().toHex()));
    }
    QString userHash() const { return QString::fromLatin1(plugin->core()->userHash().toHex()); }
    // the newest row of the client `peerHash`
    mx::TransferInfo rowOf(const QString &peerHash) const
    {
        mx::TransferInfo best;
        for (const mx::TransferInfo &t : rows)
            if (t.peer.id == peerHash && !finished.contains(t.id)) best = t;
        return best;
    }
};

QString makeFile(const QString &dir, qint64 size)
{
    const QString path = dir + QStringLiteral("/queue test file.bin");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return QString();
    QRandomGenerator rng(5);
    QByteArray buf(1 << 20, '\0');
    while (f.size() < size) {
        for (auto &c : buf) c = char(rng.bounded(256));
        f.write(buf.left(int(qMin<qint64>(buf.size(), size - f.size()))));
    }
    return path;
}

// [wine-2] one Ed2kConnection alone, fed by a raw peer on loopback: data packets (OP_SENDINGPART, 10 KB of
// payload each) as fast as the sockets take them; what it hands on is noted with the time
struct RawFeed : public QObject {
    static constexpr int kPayload = 10240;
    QTcpServer srv;
    QPointer<QTcpSocket> peer;
    DownAskCountingLimiter limiter;
    Ed2kConnection *conn = nullptr;
    QElapsedTimer clock;
    qint64 received = 0;                       // payload bytes of the data packets handed on
    qint64 controlMs = -1, receivedAtControl = -1, closedMs = -1, receivedAtClose = -1;
    RawFeed() { limiter.setLimitLan(true); }   // loopback is a LAN peer: limited too
    ~RawFeed() override { delete conn; }
    bool start(bool withLimiter = true)
    {
        connect(&srv, &QTcpServer::newConnection, this, [this] {
            peer = srv.nextPendingConnection();
            connect(peer, &QTcpSocket::bytesWritten, this, [this] { feed(); });
        });
        if (!srv.listen(QHostAddress::LocalHost)) return false;
        conn = new Ed2kConnection();
        if (withLimiter) conn->setLimiter(&limiter);
        conn->setMaxPacket(1024 * 1024);
        connect(conn, &Ed2kConnection::packetReceived, this, [this](const Packet &p) {
            if (p.opcode == OP_QUEUERANKING) { controlMs = clock.elapsed(); receivedAtControl = received; return; }
            received += p.payload.size();
        });
        connect(conn, &Ed2kConnection::closed, this, [this](const QString &) { closedMs = clock.elapsed(); receivedAtClose = received; });
        clock.start();
        conn->connectToHost(QStringLiteral("127.0.0.1"), srv.serverPort());
        return QTest::qWaitFor([this] { return peer && conn->isConnected(); }, 5000);
    }
    // the packets to send, in order, written while the peer's socket holds less than 1 MB
    QList<QByteArray> toSend;
    bool closeWhenSent = false;
    void feed()
    {
        while (peer && !toSend.isEmpty() && peer->bytesToWrite() < 1024 * 1024) peer->write(toSend.takeFirst());
        if (peer && toSend.isEmpty() && closeWhenSent) { closeWhenSent = false; peer->disconnectFromHost(); }
    }
    void sendData(qint64 bytes)
    {
        const QByteArray one = encodePacket(PROT_EDONKEY, OP_SENDINGPART, QByteArray(kPayload, 'd'));
        for (qint64 n = 0; n < bytes; n += kPayload) toSend.append(one);
        feed();
    }
    void sendControl() { toSend.append(encodePacket(PROT_EMULE, OP_QUEUERANKING, QByteArray(12, '\0'))); feed(); }
    void closeAfterSending() { closeWhenSent = true; feed(); }
    // waits until `bytes` more were handed on; the time it took in ms, -1 when not within the timeout. A plain
    // event loop: QTest's waits sleep 10 ms between their rounds, which caps what an unlimited read can do
    template <typename Pred> bool waitFor(Pred done, int timeoutMs)
    {
        if (done()) return true;
        QEventLoop loop;
        connect(conn, &Ed2kConnection::packetReceived, &loop, [&] { if (done()) loop.quit(); });
        connect(conn, &Ed2kConnection::closed, &loop, [&] { if (done()) loop.quit(); }, Qt::QueuedConnection);
        QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
        loop.exec();
        return done();
    }
    qint64 msUntilMore(qint64 bytes, int timeoutMs)
    {
        const qint64 target = received + bytes;
        QElapsedTimer t;
        t.start();
        return waitFor([&] { return received >= target; }, timeoutMs) ? t.elapsed() : -1;
    }
    qint64 lastWaitMs = 0;   // how long the last rate() took: a timer of this thread that came late shows here
    double rate(int ms)   // payload bytes a second over the next ms
    {
        const qint64 r0 = received;
        QElapsedTimer t;
        t.start();
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
        lastWaitMs = t.elapsed();
        return double(received - r0) * 1000.0 / double(lastWaitMs);
    }
};

// [slots-615] An eMule-family downloader holding an upload slot, asking the way eMule 0.50a does (DownloadClient.cpp
// SendBlockRequests): three 180 KiB blocks ahead, only blocks not asked before, a new one for each one received whole,
// from its own place in the file and around. The file bytes of OP_SENDINGPART are counted as they come.
class SlotPeer : public QObject {
public:
    QTcpSocket sock;
    QByteArray userHash, fileHash;
    qint64 fileSize = 0, next = 0, got = 0;
    bool accepted = false;
    QList<std::pair<qint64, qint64>> pending;   // asked: block start, bytes still to come
    SlotPeer(char seed, const QByteArray &hash, qint64 size, qint64 start) : fileHash(hash), fileSize(size), next(start)
    {
        userHash = QByteArray(16, seed);
        userHash[5] = 0x0e;    // eMule's mark
        userHash[14] = 0x6f;
        connect(&sock, &QTcpSocket::readyRead, this, &SlotPeer::take);
        // [rev-slots-615] a slow reader: slowBps a second, in steps of 50 ms
        connect(&slowTick, &QTimer::timeout, this, [this] {
            allowance = qMin(allowance + slowBps / 20, slowBps / 10);
            take();
        });
    }
    QHostAddress from;       // [rev-slots-615] the local address to connect from (none: any)
    qint64 slowBps = 0;      // [rev-slots-615] reads at most this much a second (0: at once)
    qint64 allowance = 0;
    QTimer slowTick;
    void send(quint8 proto, quint8 opcode, const QByteArray &payload)
    {
        QByteArray d;
        d.append(char(proto));
        const quint32 len = quint32(payload.size() + 1);
        for (int i = 0; i < 4; ++i) d.append(char((len >> (8 * i)) & 0xff));
        d.append(char(opcode));
        d.append(payload);
        sock.write(d);
    }
    bool open(quint16 port)
    {
        if (!from.isNull() && !sock.bind(from, 0)) return false;   // [rev-slots-615]
        if (slowBps > 0) sock.setReadBufferSize(4096);
        sock.connectToHost(QHostAddress::LocalHost, port);
        if (!sock.waitForConnected(5000)) return false;
        if (slowBps > 0) {   // [rev-slots-615] a small receive window, so the sender feels the slow reading soon
            sock.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 16384);
            slowTick.start(50);
        }
        Writer w;
        w.u8(16).hash16(userHash).u32(ipFromString(QStringLiteral("127.0.0.1"))).u16(4662);
        TagList tags;
        tags << Tag::makeStr(CT_NAME, QStringLiteral("slot peer")) << Tag::makeInt(CT_VERSION, 0x3c)
             << Tag::makeInt(CT_EMULE_MISCOPTIONS1, (4u << 24) | (4u << 12) | (2u << 8))
             << Tag::makeInt(CT_EMULE_VERSION, 50u << 10);
        writeTagList(w, tags, false);
        w.u32(0).u16(0);
        send(PROT_EDONKEY, OP_HELLO, w.take());
        Writer q;
        q.hash16(fileHash);
        send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
        return true;
    }
    void ask()
    {
        QList<std::pair<qint64, qint64>> fresh;
        while (pending.size() < 3) {
            if (next >= fileSize) next = 0;
            const qint64 e = qMin(fileSize, next + EMBLOCKSIZE);
            pending.append({next, e - next});
            fresh.append({next, e});
            next = e;
        }
        if (fresh.isEmpty()) return;
        Writer w;
        w.hash16(fileHash);
        for (int i = 0; i < 3; ++i) w.u32(i < fresh.size() ? quint32(fresh[i].first) : 0u);
        for (int i = 0; i < 3; ++i) w.u32(i < fresh.size() ? quint32(fresh[i].second) : 0u);
        send(PROT_EDONKEY, OP_REQUESTPARTS, w.data());
    }
    void take()
    {
        if (slowBps > 0) {   // [rev-slots-615]
            const qint64 n = qMin<qint64>(allowance, sock.bytesAvailable());
            if (n > 0) { m_buf += sock.read(n); allowance -= n; }
        } else {
            m_buf += sock.readAll();
        }
        bool more = false;
        while (m_buf.size() >= 6) {
            quint32 len = 0;
            for (int i = 0; i < 4; ++i) len |= quint32(quint8(m_buf[1 + i])) << (8 * i);
            if (m_buf.size() < 5 + qsizetype(len)) break;
            const quint8 proto = quint8(m_buf[0]), op = quint8(m_buf[5]);
            if (proto == PROT_EDONKEY && op == OP_ACCEPTUPLOADREQ) {
                accepted = true;
                more = true;
            } else if (proto == PROT_EDONKEY && op == OP_SENDINGPART && len > 25) {
                const QByteArray head = m_buf.mid(6, 24);
                Reader r(head);
                r.hash16();
                const qint64 s = r.u32(), n = qint64(len) - 25;
                got += n;
                for (qsizetype i = 0; i < pending.size(); ++i) {
                    if (s < pending[i].first || s >= pending[i].first + EMBLOCKSIZE) continue;
                    if ((pending[i].second -= n) <= 0) { pending.removeAt(i); more = true; }
                    break;
                }
            }
            m_buf.remove(0, 5 + qsizetype(len));
        }
        if (more && accepted) ask();
    }
private:
    QByteArray m_buf;
};

// [slots-615] what each upload delivered, bucket by bucket (bucketMs), over windowMs after warmMs; the limiter's eD2k
// upload asks in that time. A plain event loop with a precise timer (QTest's waits sleep between their rounds)
struct Shares {
    QList<QList<qint64>> buckets;   // per upload
    QList<qint64> got;              // per upload, the whole window
    double secs = 0;
    qint64 asks = 0;
    qint64 total() const { qint64 t = 0; for (qint64 g : got) t += g; return t; }
    double smallestToLargest() const
    {
        qint64 lo = LLONG_MAX, hi = 0;
        for (qint64 g : got) { lo = qMin(lo, g); hi = qMax(hi, g); }
        return hi > 0 ? double(lo) / double(hi) : 0.0;
    }
    // the longest time an upload delivered less than `floor` bytes in every bucket, in ms
    qint64 longestStarvedMs(int bucketMs, double floor) const
    {
        qint64 worst = 0;
        for (const QList<qint64> &b : buckets) {
            qint64 run = 0;
            for (qint64 n : b) { run = double(n) >= floor ? 0 : run + bucketMs; worst = qMax(worst, run); }
        }
        return worst;
    }
};
// a tenth of an even share of the limit in one bucket: less is nothing to speak of (one starved upload got the few bytes
// the others left: 1 KiB/s of 100)
double starvedBelow(double limitBps, qsizetype uploads, int bucketMs) { return limitBps / double(uploads) * bucketMs / 1000.0 / 10.0; }
Shares measureShares(const std::vector<std::unique_ptr<SlotPeer>> &peers, DownAskCountingLimiter &lim, int warmMs, int windowMs,
                     int bucketMs)
{
    auto spinFor = [](int ms, const std::function<void()> &each, int stepMs) {
        QEventLoop loop;
        QTimer step;
        step.setTimerType(Qt::PreciseTimer);
        QObject::connect(&step, &QTimer::timeout, &loop, [&] { if (each) each(); });
        QTimer::singleShot(ms, Qt::PreciseTimer, &loop, &QEventLoop::quit);
        step.start(stepMs);
        loop.exec();
    };
    spinFor(warmMs, nullptr, 1000);
    Shares s;
    QList<qint64> last;
    for (const auto &p : peers) { last << p->got; s.buckets << QList<qint64>(); s.got << 0; }
    const qint64 a0 = lim.upAsks;
    QElapsedTimer t;
    t.start();
    spinFor(windowMs, [&] {
        for (qsizetype i = 0; i < qsizetype(peers.size()); ++i) {
            s.buckets[i] << peers[size_t(i)]->got - last[i];
            s.got[i] += peers[size_t(i)]->got - last[i];
            last[i] = peers[size_t(i)]->got;
        }
    }, bucketMs);
    s.secs = double(t.elapsed()) / 1000.0;
    s.asks = lim.upAsks - a0;
    return s;
}
// one line per upload: KiB of each second, then the summary
void printShares(const QString &what, const Shares &s, int bucketMs, double limitBps)
{
    const int per = qMax(1, 1000 / bucketMs);
    for (qsizetype i = 0; i < s.buckets.size(); ++i) {
        QStringList secs;
        for (qsizetype b = 0; b + per <= s.buckets[i].size(); b += per) {
            qint64 n = 0;
            for (int k = 0; k < per; ++k) n += s.buckets[i][b + k];
            secs << QString::number(double(n) / 1024, 'f', 0);
        }
        qInfo("  %s upload %d, KiB per second: %s", qPrintable(what), int(i + 1), qPrintable(secs.join(QLatin1Char(' '))));
    }
    QStringList each;
    for (qint64 g : s.got) each << QString::number(double(g) / 1024 / s.secs, 'f', 0);
    qInfo("%s: KiB/s each [%s], total %.0f KiB/s of %.0f, smallest/largest %.2f, longest starved %lld ms, limiter asks/s %.0f",
          qPrintable(what), qPrintable(each.join(QLatin1Char(' '))), double(s.total()) / 1024 / s.secs, limitBps / 1024,
          s.smallestToLargest(), s.longestStarvedMs(bucketMs, starvedBelow(limitBps, s.got.size(), bucketMs)), double(s.asks) / s.secs);
}

} // namespace

class TstEd2kGlue3 : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { mx::registerMetaTypes(); }
    void queueControlAndAccounting();
    void transfersObeySharedLimits();   // [bw-1]
    void limitedReadsInSteps();         // [wine-2]
    void tailReadWhenThePeerCloses();   // [wine-2]
    void controlPacketsBehindData();    // [wine-2]
    void unlimitedReadsAtOnce();        // [wine-2]
    void slotsShareTheLimit_data();     // [slots-615]
    void slotsShareTheLimit();
    void revShares_data();              // [rev-slots-615] the reviewer's rows (MX_REV_SLOTS=1)
    void revShares();
    void revJoinLeave();
    void revSlowReader_data();
    void revSlowReader();
    void revExemptBeside();
    void revLimitChanges();
    void revStopStart();
};

void TstEd2kGlue3::queueControlAndAccounting()
{
    Node a(1), b1, b2, b3;
    a.limiter.setLimits(0, 1536 * 1024);   // the first session lasts several seconds
    a.limiter.setLimitLan(true);            // [bw-1] loopback is a LAN peer: exempt unless limitLan
    const QString src = makeFile(a.dir.path(), 3 * PARTSIZE + 4321);
    const mx::SharedFile sf = a.lib.addFile(src);
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    struct Dl { Node *n; mx::RangeSource *rs; mxtest::SimpleDownloader *dl; };
    QList<Dl> dls;
    for (Node *n : {&b1, &b2, &b3}) {
        mx::SearchSource ss;
        ss.net = mx::Net::ED2K;
        ss.uri = a.uri();
        mx::RangeSource *rs = n->plugin->openSource(QStringLiteral("q"), sf.hashes, sf.size, ss);
        QVERIFY(rs);
        auto *dl = new mxtest::SimpleDownloader(n->dir.path() + QStringLiteral("/out.bin"), sf.size, sf.hashes.ed2k, this);
        connect(n->plugin, &mx::NetworkPlugin::hashSetLearned, dl, [dl](const QString &, const QString &, qint64, const QList<QByteArray> &h) { dl->setPartHashes(h); });
        dls.append({n, rs, dl});
    }
    UploadManager *um = a.plugin->core()->uploads();

    // b1 gets the only slot
    dls[0].dl->addSource(dls[0].rs);
    QTRY_VERIFY_WITH_TIMEOUT(a.rowOf(b1.userHash()).state == mx::TransferState::Transferring, 20000);
    // b2 and b3 wait: reported as Queued rows with their positions
    dls[1].dl->addSource(dls[1].rs);
    QTRY_VERIFY_WITH_TIMEOUT(!a.rowOf(b2.userHash()).id.isEmpty() && a.rowOf(b2.userHash()).state == mx::TransferState::Queued, 20000);
    dls[2].dl->addSource(dls[2].rs);
    QTRY_VERIFY_WITH_TIMEOUT(!a.rowOf(b3.userHash()).id.isEmpty() && a.rowOf(b3.userHash()).state == mx::TransferState::Queued, 20000);
    const QString id2 = a.rowOf(b2.userHash()).id, id3 = a.rowOf(b3.userHash()).id;
    QVERIFY(!id2.isEmpty() && !id3.isEmpty() && id2 != id3);
    QCOMPARE(um->waitingUploadIds(), (QStringList{id2, id3}));
    QTRY_COMPARE(a.rowOf(b2.userHash()).queuePosition, 1);
    QTRY_COMPARE(a.rowOf(b3.userHash()).queuePosition, 2);
    QVERIFY(a.rowOf(b3.userHash()).statusText.startsWith(QStringLiteral("Queued (position 2 of 2)")));
    QCOMPARE(a.rowOf(b3.userHash()).name, sf.name);

    // priority: b3 high → front of the queue
    QVERIFY(a.plugin->setUploadPriority(id3, 1));
    QCOMPARE(um->waitingUploadIds(), (QStringList{id3, id2}));
    QCOMPARE(a.rows.value(id3).queuePosition, 1);
    QCOMPARE(a.rows.value(id3).priority, 1);
    QCOMPARE(a.rows.value(id2).queuePosition, 2);
    QVERIFY(!a.plugin->setUploadPriority(QStringLiteral("nope"), 1));

    // "Start Transfer" on b2: a second slot although only one is configured; the row keeps its id
    QVERIFY(a.plugin->startUploadNow(id2));
    QTRY_COMPARE_WITH_TIMEOUT(a.rows.value(id2).state, mx::TransferState::Transferring, 20000);
    QCOMPARE(um->activeUploads(), 2);
    QCOMPARE(um->waitingUploadIds(), QStringList{id3});
    QVERIFY(!a.plugin->startUploadNow(QStringLiteral("nope")));

    // cancel the waiting b3: its row goes away, the queue is empty
    a.plugin->cancelUpload(id3);
    QVERIFY(a.finished.contains(id3));
    QVERIFY(um->waitingUploadIds().isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(a.rows.value(id2).done > 0, 20000);
    QTest::qWait(1500);
    QVERIFY(um->waitingUploadIds().isEmpty());   // b3 is not taken back right away

    // bandwidth accounting: payload = what the upload manager sent; wire adds protocol traffic
    const qint64 payUp = a.limiter.payloadTotal(mx::RateLimiter::Up, mx::Net::ED2K);
    const qint64 wireUp = a.limiter.total(mx::RateLimiter::Up, mx::Net::ED2K);
    QVERIFY(payUp > 0);
    QCOMPARE(payUp, um->totalUploaded());
    QVERIFY2(wireUp > payUp, qPrintable(QStringLiteral("%1 %2").arg(wireUp).arg(payUp)));
    QVERIFY(wireUp < payUp + payUp / 20 + 64 * 1024);   // overhead is a few percent
    const qint64 rx = dls[0].dl->receivedBytes() + dls[1].dl->receivedBytes();
    qint64 payDown = 0, wireDown = 0;
    for (Node *n : {&b1, &b2}) {
        payDown += n->limiter.payloadTotal(mx::RateLimiter::Down, mx::Net::ED2K);
        wireDown += n->limiter.total(mx::RateLimiter::Down, mx::Net::ED2K);
    }
    QVERIFY2(payDown >= rx && payDown <= rx + 2 * 184320, qPrintable(QStringLiteral("%1 %2").arg(payDown).arg(rx)));
    QVERIFY(wireDown > payDown);
    qInfo() << "a sent payload" << payUp << "wire" << wireUp << "; b1+b2 got payload" << payDown << "wire" << wireDown;
    for (auto &d : dls) { d.rs->close(); delete d.rs; delete d.dl; }
}

// [bw-1] an eD2k transfer over loopback with the core's shared limiters on both ends: the uploader's
// limit holds, then the downloader's, a change applies while it runs, a LAN peer is exempt unless
// bandwidth/limitLan, unlimited is unlimited
void TstEd2kGlue3::transfersObeySharedLimits()
{
    Node a(2), b;
    a.limiter.setLimitLan(true);
    b.limiter.setLimitLan(true);
    const QString src = makeFile(a.dir.path(), 4 * PARTSIZE);
    const mx::SharedFile sf = a.lib.addFile(src);
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    mx::SearchSource ss;
    ss.net = mx::Net::ED2K;
    ss.uri = a.uri();
    mx::RangeSource *rs = b.plugin->openSource(QStringLiteral("bw"), sf.hashes, sf.size, ss);
    QVERIFY(rs);
    auto *dl = new mxtest::SimpleDownloader(b.dir.path() + QStringLiteral("/out.bin"), sf.size, sf.hashes.ed2k, this);
    connect(b.plugin, &mx::NetworkPlugin::hashSetLearned, dl, [dl](const QString &, const QString &, qint64, const QList<QByteArray> &h) { dl->setPartHashes(h); });
    a.limiter.setLimits(0, 200 * 1024);   // uploader: 200 KB/s
    dl->addSource(rs);
    QTRY_VERIFY_WITH_TIMEOUT(dl->receivedBytes() > 0, 20000);
    // [flaky-3] the waits of the measurements run a plain event loop, as the program runs: QTest's waits sleep
    // 10 ms between their rounds, and both ends of the transfer run on this thread. While the download was limited
    // a round moved about one data packet (10 KB) of the unlimited sender: with QTest's sleeps made 60 ms long the
    // downloader was offered 171 KB/s at a 400 KB/s limit and asked every 60 ms, as on the macOS arm64 runner
    // (202 and 210 KB/s, every 61 ms)
    auto spin = [](auto done, int timeoutMs) {
        QEventLoop loop;
        QTimer poll;
        poll.setInterval(10);
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if (done()) loop.quit(); });
        QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
        poll.start();
        if (!done()) loop.exec();
        return done();
    };
    // [flaky-2] a limit is measured where it is kept: what the limiter granted over the time it was asked
    // (DownAskCountingLimiter::Asked), in a window that lasts until it was asked for `ms`. On the clock the limit
    // must never be exceeded; and while held back, the connection asks again within the 100 ms the bucket holds
    // (its retry: 40 ms), most of the time: the median gap between two asks
    // [flaky-3] a limit is reached only where more than the limit is offered: the lower bound applies to the asks
    // that left bytes waiting (the supply was above the limit then; on Linux almost every ask), at least 0.8 of the
    // limit over their time; the upper bound to all of them, and to what was delivered on the clock
    struct Measured {
        double limited = 0, delivered = 0, heldLimited = 0;
        qint64 wallMs = 0, askedMs = 0, heldMs = 0, medianGapMs = -1;
    };
    auto measure = [&](DownAskCountingLimiter &lim, mx::RateLimiter::Dir d, int ms) {
        spin([] { return false; }, 1500);   // a change settles
        DownAskCountingLimiter::Asked &a = lim.asked[d == mx::RateLimiter::Up ? 1 : 0];
        const qint64 r0 = dl->receivedBytes(), g0 = a.granted, c0 = a.coveredMs, h0 = a.heldMs, hg0 = a.heldGranted;
        const qsizetype n0 = a.gapsMs.size();
        QElapsedTimer t;
        t.start();
        (void)spin([&] { return a.coveredMs - c0 >= ms; }, 10 * ms);
        Measured m;
        m.wallMs = t.elapsed();
        m.askedMs = a.coveredMs - c0;
        m.heldMs = a.heldMs - h0;
        m.limited = double(a.granted - g0) * 1000.0 / double(qMax<qint64>(1, m.askedMs));
        m.heldLimited = double(a.heldGranted - hg0) * 1000.0 / double(qMax<qint64>(1, m.heldMs));
        m.delivered = double(dl->receivedBytes() - r0) * 1000.0 / double(qMax<qint64>(1, m.wallMs));
        QList<qint64> gaps = a.gapsMs.mid(n0);
        std::sort(gaps.begin(), gaps.end());
        if (!gaps.isEmpty()) m.medianGapMs = gaps.at(gaps.size() / 2);
        return m;
    };
    auto problem = [](const Measured &m, int limit, int ms) {
        if (m.askedMs < ms) return QStringLiteral("asked for %1 ms in %2 ms").arg(m.askedMs).arg(m.wallMs);
        if (m.limited > limit * 1.12) return QStringLiteral("granted %1 B/s while asked").arg(m.limited, 0, 'f', 0);
        if (m.heldMs >= mx::CoreRateLimiter::kSliceMs && m.heldLimited < limit * 0.8)
            return QStringLiteral("granted %1 B/s while bytes were waiting (%2 ms)").arg(m.heldLimited, 0, 'f', 0).arg(m.heldMs);
        if (m.delivered > limit * 1.12) return QStringLiteral("delivered %1 B/s").arg(m.delivered, 0, 'f', 0);
        if (m.medianGapMs < 0 || m.medianGapMs > mx::CoreRateLimiter::kSliceMs) return QStringLiteral("median gap between asks %1 ms").arg(m.medianGapMs);
        return QString();
    };
    const Measured up = measure(a.limiter, mx::RateLimiter::Up, 6000);
    qInfo("eD2k upload limit 200 KB/s: %.0f B/s granted while asked (%lld of %lld ms, median gap %lld ms), %.0f B/s while bytes "
          "were waiting (%lld ms), %.0f B/s delivered", up.limited, up.askedMs, up.wallMs, up.medianGapMs, up.heldLimited, up.heldMs,
          up.delivered);
    QVERIFY2(problem(up, 200 * 1024, 6000).isEmpty(), qPrintable(problem(up, 200 * 1024, 6000)));
    // the downloader's limit: 120 KB/s, the uploader unlimited
    // [wine-2] how often the download asks the limiter: the read retry reads what was refilled, a readyRead
    // while it waits reads nothing on its own (that read a few bytes at a time, thousands of times a second)
    QElapsedTimer asking;
    auto asksPerSecond = [&](qint64 asks0) { return (b.limiter.downAsks - asks0) * 1000 / qMax<qint64>(1, asking.elapsed()); };
    b.limiter.setLimits(120 * 1024, 0);
    a.limiter.setLimits(0, 0);
    qint64 asks0 = b.limiter.downAsks;
    asking.start();
    const Measured down = measure(b.limiter, mx::RateLimiter::Down, 6000);
    const qint64 asks = asksPerSecond(asks0);
    qInfo("eD2k download limit 120 KB/s: %.0f B/s granted while asked (%.1f %%; %lld of %lld ms, median gap %lld ms), %.0f B/s "
          "while bytes were waiting (%lld ms), %.0f B/s delivered, %lld asks of the limiter a second", down.limited,
          down.limited * 100 / (120 * 1024), down.askedMs, down.wallMs, down.medianGapMs, down.heldLimited, down.heldMs, down.delivered, asks);
    QVERIFY2(problem(down, 120 * 1024, 6000).isEmpty(), qPrintable(problem(down, 120 * 1024, 6000)));
    QVERIFY2(asks < 150, qPrintable(QString::number(asks)));
    // a change while it runs
    b.limiter.setLimits(400 * 1024, 0);
    asks0 = b.limiter.downAsks;
    asking.start();
    const Measured down2 = measure(b.limiter, mx::RateLimiter::Down, 5000);
    const qint64 asks2 = asksPerSecond(asks0);
    qInfo("eD2k download limit changed to 400 KB/s: %.0f B/s granted while asked (%.1f %%; %lld of %lld ms, median gap %lld ms), "
          "%.0f B/s while bytes were waiting (%lld ms), %.0f B/s delivered, %lld asks of the limiter a second", down2.limited,
          down2.limited * 100 / (400 * 1024), down2.askedMs, down2.wallMs, down2.medianGapMs, down2.heldLimited, down2.heldMs,
          down2.delivered, asks2);
    QVERIFY2(problem(down2, 400 * 1024, 5000).isEmpty(), qPrintable(problem(down2, 400 * 1024, 5000)));
    QVERIFY2(asks2 < 150, qPrintable(QString::number(asks2)));
    // LAN peers exempt (the default): far above the limit
    b.limiter.setLimitLan(false);
    const qint64 charged = b.limiter.chargedTotal(mx::RateLimiter::Down);
    // [flaky-3] from the change on, until the file is complete or for 2 s: in this loop the rest of the file can
    // come within a second
    const qint64 lan0 = dl->receivedBytes();
    QElapsedTimer lanClock;
    lanClock.start();
    (void)spin([&] { return dl->done(); }, 2000);
    const qint64 lanMs = lanClock.elapsed(), lanBytes = dl->receivedBytes() - lan0;
    const double lan = double(lanBytes) * 1000.0 / double(qMax<qint64>(1, lanMs));
    qInfo("eD2k download from a LAN peer, limit 400 KB/s, LAN exempt: %.0f B/s (%lld bytes in %lld ms)", lan, lanBytes, lanMs);
    // [flaky-2] above the limit (it was 1500 KB/s: a loaded machine moved 670 to 860 KB/s); that the limit does
    // not apply is what the limiter says below: nothing charged, all of it exempt
    QVERIFY2(lan > 400 * 1024 * 1.12 || dl->done(), qPrintable(QString::number(lan)));
    QVERIFY(b.limiter.chargedTotal(mx::RateLimiter::Down) - charged < 128 * 1024);
    QVERIFY(b.limiter.exemptTotal(mx::RateLimiter::Down) > 1024 * 1024);
    rs->close();   // the downloader (child of the test) goes with the test, as in the test above
}

// [wine-2] a limited read: steps of the read retry, the limit kept; raised or switched off while the retry
// waits, the full speed comes at the next step (50 ms)
void TstEd2kGlue3::limitedReadsInSteps()
{
    RawFeed f;
    QVERIFY(f.start());
    f.limiter.setLimits(400 * 1024, 0);
    f.sendData(10 * 1024 * 1024);
    QVERIFY(f.msUntilMore(1, 5000) >= 0);
    QTest::qWait(1000);   // the first burst is spent
    const qint64 asks0 = f.limiter.downAsks;
    QElapsedTimer t;
    t.start();
    const double r = f.rate(3000);
    const qint64 asks = (f.limiter.downAsks - asks0) * 1000 / qMax<qint64>(1, t.elapsed());
    qInfo("limit 400 KB/s: %.0f B/s of payload (%.1f %%), %lld asks of the limiter a second; a 3000 ms timer fired after %lld ms",
          r, r * 100 / (400 * 1024), asks, f.lastWaitMs);
    QVERIFY2(r > 400 * 1024 * 0.9 && r < 400 * 1024 * 1.1, qPrintable(QString::number(r)));
    // raised to 1600 KB/s: 256 KB more take 160 ms at the new rate, plus at most one step
    f.limiter.setLimits(1600 * 1024, 0);
    const qint64 raised = f.msUntilMore(256 * 1024, 5000);
    const double r2 = f.rate(1000);
    qInfo("raised to 1600 KB/s: 256 KB more in %lld ms, then %.0f B/s (%.1f %%)", raised, r2, r2 * 100 / (1600 * 1024));
    QVERIFY2(raised >= 0 && raised < 160 + 50 + 100, qPrintable(QString::number(raised)));
    QVERIFY2(r2 > 1600 * 1024 * 0.9 && r2 < 1600 * 1024 * 1.1, qPrintable(QString::number(r2)));
    // switched off: 1 MB more (2.5 s at 400 KB/s) within one step and the copying
    f.limiter.setLimits(0, 0);
    const qint64 off = f.msUntilMore(1024 * 1024, 5000);
    qInfo("limit switched off: 1 MB more in %lld ms", off);
    QVERIFY2(off >= 0 && off < 50 + 100, qPrintable(QString::number(off)));
    QVERIFY2(asks < 150, qPrintable(QString::number(asks)));   // checked last, so that every number above is printed
}

// [wine-2] the peer sends and closes while the limit still holds part of it in the socket: all of it is handed
// on before the connection is finished (it is read at once, it came over the wire already)
void TstEd2kGlue3::tailReadWhenThePeerCloses()
{
    RawFeed f;
    QVERIFY(f.start());
    f.limiter.setLimits(100 * 1024, 0);
    const qint64 sent = 60 * RawFeed::kPayload;   // 600 KB: 6 s at the limit
    f.sendData(sent);
    f.closeAfterSending();
    QVERIFY(f.waitFor([&] { return f.closedMs >= 0; }, 15000));
    qInfo("600 KB at 100 KB/s, the peer closed after sending: %lld bytes handed on before the close at %lld ms", f.receivedAtClose, f.closedMs);
    QCOMPARE(f.receivedAtClose, sent);
}

// [wine-2] a control packet behind limited data comes with the data before it, not later; alone, it is read
// when it comes
void TstEd2kGlue3::controlPacketsBehindData()
{
    RawFeed f;
    QVERIFY(f.start());
    f.limiter.setLimits(200 * 1024, 0);
    const qint64 before = 40 * RawFeed::kPayload;
    f.sendData(before);
    f.sendControl();
    f.sendData(20 * RawFeed::kPayload);
    QVERIFY(f.waitFor([&] { return f.controlMs >= 0; }, 10000));
    const double expectMs = double(before) * 1000 / (200 * 1024);
    qInfo("queue ranking behind 400 KB at 200 KB/s: at %lld ms (%.0f ms at the limit), after %lld bytes", f.controlMs, expectMs, f.receivedAtControl);
    QCOMPARE(f.receivedAtControl, before);
    QVERIFY2(f.controlMs < expectMs + 300, qPrintable(QString::number(f.controlMs)));
    QVERIFY(f.waitFor([&] { return f.received == before + 20 * RawFeed::kPayload; }, 10000));
    QTest::qWait(200);
    f.controlMs = -1;
    const qint64 sentAt = f.clock.elapsed();
    f.sendControl();
    QVERIFY(f.waitFor([&] { return f.controlMs >= 0; }, 5000));
    qInfo("queue ranking alone: %lld ms", f.controlMs - sentAt);
    QVERIFY2(f.controlMs - sentAt < 50, qPrintable(QString::number(f.controlMs - sentAt)));   // the bucket is full: no wait
}

// [wine-2] without a download limit (none set, or no limiter: the server connection) the read retry never
// starts, so every readyRead reads all
void TstEd2kGlue3::unlimitedReadsAtOnce()
{
    for (const bool withLimiter : {true, false}) {
        RawFeed f;
        QVERIFY(f.start(withLimiter));
        QElapsedTimer t;
        t.start();
        f.sendData(20 * 1024 * 1024);
        const qint64 ms = f.msUntilMore(20 * 1024 * 1024, 20000);
        qInfo("%s: 20 MB in %lld ms", withLimiter ? "no limit set" : "no limiter", ms);
        QVERIFY2(ms >= 0 && ms < 5000, qPrintable(QString::number(ms)));
    }
}

// [slots-615] several eD2k uploads under the core's limiter, each to a downloader that asks as eMule does. Every
// connection had a retry timer of its own with the same period (40 ms) and kept what it was granted until a whole packet
// (10 KiB) could go, and a write done or a packet read asked the limiter at once: one connection took nearly everything,
// the others a packet now and then (three uploads at 300 KB/s: 294, 4 and 1 KiB/s; 1 MB/s: 1020, 0, 0). Checked over
// 3 s: no upload under 0.4 of another (the fault gave 0.00 to 0.03; even shares gave 0.68 at worst on a loaded machine), none starved for 2 s or more (less than a tenth of an even share in every
// 250 ms), the total close to the limit, a few asks of the limiter a second per upload
void TstEd2kGlue3::slotsShareTheLimit_data()
{
    QTest::addColumn<int>("uploads");
    QTest::addColumn<int>("kbs");
    QTest::newRow("3 at 300 KB/s") << 3 << 300;
    QTest::newRow("4 at 64 KB/s") << 4 << 64;
    QTest::newRow("3 at 1 MB/s") << 3 << 1024;
}

void TstEd2kGlue3::slotsShareTheLimit()
{
    QFETCH(int, uploads);
    QFETCH(int, kbs);
    constexpr int kBucketMs = 250;
    Node a(uploads);
    a.limiter.setLimitLan(true);   // loopback is a LAN peer: limited too
    a.limiter.setLimits(0, kbs * 1024);
    const mx::SharedFile sf = a.lib.addFile(makeFile(a.dir.path(), PARTSIZE + 4321));
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    std::vector<std::unique_ptr<SlotPeer>> peers;
    for (int i = 0; i < uploads; ++i) {
        peers.push_back(std::make_unique<SlotPeer>(char(0x41 + i), sf.hashes.ed2k, sf.size, qint64(i) * 13 * EMBLOCKSIZE));
        QVERIFY(peers.back()->open(a.plugin->core()->tcpPort()));
    }
    for (const auto &p : peers) QTRY_VERIFY_WITH_TIMEOUT(p->accepted, 10000);
    const Shares s = measureShares(peers, a.limiter, 1000, 3000, kBucketMs);
    const double limit = kbs * 1024.0;
    printShares(QStringLiteral("%1 eD2k uploads at %2 KB/s").arg(uploads).arg(kbs), s, kBucketMs, limit);
    QStringList bad;
    if (s.smallestToLargest() < 0.4) bad << QStringLiteral("one upload starves the others");
    const qint64 starved = s.longestStarvedMs(kBucketMs, starvedBelow(limit, uploads, kBucketMs));
    if (starved >= 2000) bad << QStringLiteral("an upload starved for %1 ms").arg(starved);
    // [flaky-2] a loaded machine keeps the limit, it may not reach it: the lower bound is loose
    const double total = double(s.total()) / s.secs;
    if (total < 0.8 * limit) bad << QStringLiteral("total under the limit");
    if (total > 1.15 * limit) bad << QStringLiteral("total over the limit");
    if (double(s.asks) / s.secs > 100.0 * uploads) bad << QStringLiteral("the limiter is asked too often");
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QStringLiteral("; "))));
}

// ============================================================================================================
// [rev-slots-615] The reviewer's rows: several eD2k uploads under the core's limiter, measured in 50 ms buckets over
// 8 s and more, printed second by second with a summary line (REV ...). Off unless MX_REV_SLOTS is set. They check
// only what must hold on any machine: no upload without a byte for 2 s or more while it has data, and the total not
// over the limit; the shares and the total under the limit are printed for the reader.
namespace {
struct RevRun {
    std::vector<std::unique_ptr<SlotPeer>> peers;
    slotsrev::Timeline tl;
    void openPeer(Node &a, const mx::SharedFile &sf, int i, qint64 slowBps = 0, const QHostAddress &from = QHostAddress())
    {
        peers.push_back(std::make_unique<SlotPeer>(char(0x41 + i), sf.hashes.ed2k, sf.size, qint64(i) * 7 * EMBLOCKSIZE % sf.size));
        peers.back()->slowBps = slowBps;
        peers.back()->from = from;
        QVERIFY(peers.back()->open(a.plugin->core()->tcpPort()));
    }
    void run(Node &a, int ms, QList<std::pair<int, std::function<void()>>> events = {})
    {
        slotsrev::run(tl, ms, 50, [this] { return int(peers.size()); }, [this](int i) { return peers[size_t(i)]->got; },
                      [&a] { return a.limiter.upAsks; }, std::move(events));
    }
};
}

void TstEd2kGlue3::revShares_data()
{
    QTest::addColumn<int>("uploads");
    QTest::addColumn<int>("kbs");
    for (int n : {2, 3, 4, 8})
        for (int kbs : {64, 300, 1024}) QTest::addRow("%d at %d KB/s", n, kbs) << n << kbs;
}

void TstEd2kGlue3::revShares()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    QFETCH(int, uploads);
    QFETCH(int, kbs);
    Node a(uploads);
    a.limiter.setLimitLan(true);
    a.limiter.setLimits(0, kbs * 1024);
    const mx::SharedFile sf = a.lib.addFile(makeFile(a.dir.path(), PARTSIZE + 4321));
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    RevRun r;
    for (int i = 0; i < uploads; ++i) r.openPeer(a, sf, i);
    for (const auto &p : r.peers) QTRY_VERIFY_WITH_TIMEOUT(p->accepted, 10000);
    QTest::qWait(1500);
    r.run(a, 8000);
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("ed2k %1 at %2 KB/s").arg(uploads).arg(kbs), r.tl, kbs * 1024.0);
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
    QVERIFY2(s.total < 1.1 * kbs, "over the limit");
}

// a fourth upload starts at second 3, the first ends at second 5 (its downloader goes away): the shares follow
void TstEd2kGlue3::revJoinLeave()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    Node a(4);
    a.limiter.setLimitLan(true);
    a.limiter.setLimits(0, 300 * 1024);
    const mx::SharedFile sf = a.lib.addFile(makeFile(a.dir.path(), PARTSIZE + 4321));
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    RevRun r;
    for (int i = 0; i < 3; ++i) r.openPeer(a, sf, i);
    for (const auto &p : r.peers) QTRY_VERIFY_WITH_TIMEOUT(p->accepted, 10000);
    QTest::qWait(1500);
    r.run(a, 10000, {{3000, [&] { r.openPeer(a, sf, 3); }}, {5000, [&] { r.tl.markEnded(0); r.peers[0]->sock.abort(); }}});
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("ed2k join at 3 s, leave at 5 s, 300 KB/s"), r.tl, 300 * 1024.0);
    // the new upload's first second with a third of the limit or more, after it joined
    const QList<qint64> &b4 = r.tl.b[3];
    int firstFair = -1;
    for (int k = 0; k + 20 <= b4.size(); ++k) {
        qint64 n = 0;
        for (int j = 0; j < 20; ++j) n += qMax<qint64>(0, b4[k + j]);
        if (b4[k] >= 0 && double(n) >= 300 * 1024 / 4.0 * 0.7) { firstFair = k; break; }
    }
    int joined = 0;
    while (joined < b4.size() && b4[joined] < 0) ++joined;
    qInfo("REV ed2k join: the new upload had 70%% of a quarter of the limit in a second from %d ms after it joined",
          firstFair < 0 ? -1 : (firstFair - joined) * 50);
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
}

// one downloader reads only 20 KiB/s while an even share would be 100: do the others get what it cannot take?
void TstEd2kGlue3::revSlowReader_data()
{
    QTest::addColumn<int>("uploads");
    QTest::addColumn<int>("kbs");
    QTest::addColumn<int>("ms");
    QTest::newRow("3 at 300 KB/s") << 3 << 300 << 8000;
    QTest::newRow("2 at 64 KB/s") << 2 << 64 << 8000;
    QTest::newRow("2 at 64 KB/s, 30 s") << 2 << 64 << 30000;
}

void TstEd2kGlue3::revSlowReader()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    QFETCH(int, uploads);
    QFETCH(int, kbs);
    Node a(uploads);
    a.limiter.setLimitLan(true);
    a.limiter.setLimits(0, kbs * 1024);
    const mx::SharedFile sf = a.lib.addFile(makeFile(a.dir.path(), PARTSIZE + 4321));
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    RevRun r;
    const qint64 slow = kbs >= 300 ? 20 * 1024 : 8 * 1024;
    for (int i = 0; i < uploads; ++i) r.openPeer(a, sf, i, i == 0 ? slow : 0);
    for (const auto &p : r.peers) QTRY_VERIFY_WITH_TIMEOUT(p->accepted, 10000);
    QFETCH(int, ms);
    QTest::qWait(5000);   // the slow reader's buffers fill
    const qint64 c0 = a.limiter.chargedTotal(mx::RateLimiter::Up);
    r.run(a, ms);
    qInfo("REV ed2k slow reader: the limiter charged %.1f KiB/s in the run", double(a.limiter.chargedTotal(mx::RateLimiter::Up) - c0) / 1024 / r.tl.secs);
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("ed2k %1 at %2 KB/s, #1 reads %3 KiB/s").arg(uploads).arg(kbs).arg(slow / 1024),
                                                r.tl, kbs * 1024.0);
    // the slow one is counted packet by packet (10 KiB): at 8 KiB/s its gaps say nothing; the others must not stall
    for (int i = 1; i < uploads; ++i) QVERIFY2(s.gapMs[i] < 2000, "a fast upload went without a byte for 2 s or more");
}

// one upload to a LAN peer (exempt) beside three limited ones
void TstEd2kGlue3::revExemptBeside()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    Node a(4);
    a.limiter.setLimitLan(false);
    a.limiter.exemptOnly = QHostAddress(QStringLiteral("127.0.0.2"));
    a.limiter.setLimits(0, 300 * 1024);
    const mx::SharedFile sf = a.lib.addFile(makeFile(a.dir.path(), PARTSIZE + 4321));
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    RevRun r;
    for (int i = 0; i < 3; ++i) r.openPeer(a, sf, i);
    r.openPeer(a, sf, 3, 0, QHostAddress(QStringLiteral("127.0.0.2")));
    for (const auto &p : r.peers) QTRY_VERIFY_WITH_TIMEOUT(p->accepted, 10000);
    QTest::qWait(1500);
    r.run(a, 8000);
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("ed2k 3 limited at 300 KB/s + #4 exempt"), r.tl, 300 * 1024.0);
    const double limited = s.avg[0] + s.avg[1] + s.avg[2];
    qInfo("REV ed2k exempt: the limited ones %.1f KiB/s of 300, the exempt one %.1f KiB/s", limited, s.avg[3]);
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
}

// the limit changes while uploads are held back: 64 KB/s, off, 300 KB/s, 16 KB/s, 300 KB/s (2 s each)
void TstEd2kGlue3::revLimitChanges()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    Node a(3);
    a.limiter.setLimitLan(true);
    a.limiter.setLimits(0, 64 * 1024);
    const mx::SharedFile sf = a.lib.addFile(makeFile(a.dir.path(), PARTSIZE + 4321));
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    RevRun r;
    for (int i = 0; i < 3; ++i) r.openPeer(a, sf, i);
    for (const auto &p : r.peers) QTRY_VERIFY_WITH_TIMEOUT(p->accepted, 10000);
    QTest::qWait(1500);
    r.run(a, 10000, {{2000, [&] { a.limiter.setLimits(0, 0); }}, {4000, [&] { a.limiter.setLimits(0, 300 * 1024); }},
                     {6000, [&] { a.limiter.setLimits(0, 16 * 1024); }}, {8000, [&] { a.limiter.setLimits(0, 300 * 1024); }}});
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("ed2k limit 64, off, 300, 16, 300"), r.tl, 0);
    // what each phase gave in all, KiB/s
    QStringList phases;
    for (int ph = 0; ph < 5; ++ph) {
        qint64 n = 0;
        for (const QList<qint64> &b : r.tl.b)
            for (int k = ph * 40 + 4; k < (ph + 1) * 40 && k < b.size(); ++k) n += qMax<qint64>(0, b[k]);   // the first 200 ms left out
        phases << QString::number(double(n) / 1024 / 1.8, 'f', 0);
    }
    qInfo("REV ed2k limit phases 64/off/300/16/300 KB/s gave %s KiB/s in all", qPrintable(phases.join(QLatin1Char('/'))));
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
}

// the network off and on again (settings) while uploads are held back, then new downloaders: they share again
void TstEd2kGlue3::revStopStart()
{
    if (!slotsrev::enabled()) QSKIP("MX_REV_SLOTS");
    Node a(3);
    a.limiter.setLimitLan(true);
    a.limiter.setLimits(0, 64 * 1024);
    const mx::SharedFile sf = a.lib.addFile(makeFile(a.dir.path(), PARTSIZE + 4321));
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    {
        RevRun r;
        for (int i = 0; i < 3; ++i) r.openPeer(a, sf, i);
        for (const auto &p : r.peers) QTRY_VERIFY_WITH_TIMEOUT(p->accepted, 10000);
        QTest::qWait(1000);
        a.plugin->stop();
        QTest::qWait(300);
        a.plugin->start();
        QTest::qWait(500);
    }
    QTRY_VERIFY_WITH_TIMEOUT(a.plugin->core()->tcpPort() != 0, 5000);
    a.plugin->setSharedFiles(a.lib.sharedFiles());
    RevRun r;
    for (int i = 0; i < 3; ++i) r.openPeer(a, sf, i + 4);
    for (const auto &p : r.peers) QTRY_VERIFY_WITH_TIMEOUT(p->accepted, 10000);
    QTest::qWait(1500);
    r.run(a, 6000);
    const slotsrev::Summary s = slotsrev::print(QStringLiteral("ed2k after off/on, 3 at 64 KB/s"), r.tl, 64 * 1024.0);
    QVERIFY2(s.worstGapMs < 2000, "an upload went without a byte for 2 s or more");
    QVERIFY2(s.total > 0.5 * 64, "nearly nothing after off/on");
}

QTEST_MAIN(TstEd2kGlue3)
#include "tst_ed2k_glue3.moc"

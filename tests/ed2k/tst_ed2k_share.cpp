// SPDX-License-Identifier: GPL-3.0-or-later
// [share-ed2k] What OctoMX tells an eMule-family downloader about a file, and what it leaves in the log, checked on
// the wire with a raw client on loopback (the bytes as eMule 0.50a and aMule 2.3 send and read them):
//  * OP_FILESTATUS of a file still downloading lists its verified parts and never says "complete" (count 0) for a
//    file that has none, and a block of a part we do not have is not sent (eMule drops such a request);
//  * OP_REQUESTSOURCES / OP_REQUESTSOURCES2 are answered with the sources we know, in eMule's format and limits;
//  * a hashset request for a file whose part hashes are missing is answered (computed), or refused with
//    OP_FILEREQANSNOFIL when they cannot be computed;
//  * the Kad buddy link keeps its long idle timeout after a transfer ran on it;
//  * OP_REASKCALLBACKTCP from our buddy is answered by UDP to the downloader;
//  * every decisive step of an upload leaves one log line without names, paths, addresses or whole hashes.
#include "ed2k_connection.h"
#include "ed2k_core.h"
#include "ed2k_io.h"
#include "ed2k_opcodes.h"
#include "ed2k_peer.h"
#include "ed2k_plugin_impl.h"
#include "ed2k_source.h"
#include "ed2k_tags.h"
#include "ed2k_upload.h"
#include "test_support.h"

#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QtEndian>
#include <QtCore/QRandomGenerator>
#include <QtCore/QScopeGuard>
#include <QtCore/QTemporaryDir>
#include <QtNetwork/QNetworkDatagram>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include <memory>

using namespace mx::ed2k;

namespace {

constexpr qint64 kPart = 9728000;

bool waitFor(const std::function<bool()> &pred, int ms)
{
    QElapsedTimer t;
    t.start();
    while (!pred()) {
        if (t.elapsed() > ms) return false;
        QTest::qWait(20);
    }
    return true;
}

QString makeFile(const QString &path, qint64 size, quint32 seed)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return QString();
    QRandomGenerator g(seed);
    QByteArray buf(1 << 20, '\0');
    for (qint64 left = size; left > 0;) {
        const qint64 n = qMin<qint64>(left, buf.size());
        for (qint64 i = 0; i < n; i += 4) {
            const quint32 v = g.generate();
            memcpy(buf.data() + i, &v, size_t(qMin<qint64>(4, n - i)));
        }
        f.write(buf.constData(), n);
        left -= n;
    }
    return path;
}

struct Pkt {
    quint8 proto = 0, opcode = 0;
    QByteArray payload;
};

// A raw eMule-family client on loopback: the hello it sends says what it supports; every packet it gets is kept.
class RawPeer : public QObject {
public:
    QTcpSocket sock;
    QUdpSocket udp;
    QByteArray userHash;
    QList<Pkt> got;
    bool sx2 = true;
    quint8 sx1 = 4;
    quint8 extReq = 2;
    bool multiPacket = true;
    quint8 dataComp = 0;         // 1: takes OP_COMPRESSEDPART
    quint16 listenPort = 4662;   // what the hello says (we never listen)

    explicit RawPeer(char seed)
    {
        userHash = QByteArray(16, seed);
        userHash[5] = 0x0e;    // eMule's mark
        userHash[14] = 0x6f;
        connect(&sock, &QTcpSocket::readyRead, this, [this] { take(&sock); });
    }
    // packets read from `s` go to `got` (also from a connection the other side opened to us)
    void take(QTcpSocket *s)
    {
        m_buf += s->readAll();
        while (m_buf.size() >= 6) {
            quint32 len = 0;
            for (int i = 0; i < 4; ++i) len |= quint32(quint8(m_buf[1 + i])) << (8 * i);
            if (m_buf.size() < 5 + qsizetype(len)) break;
            Pkt p;
            p.proto = quint8(m_buf[0]);
            p.opcode = quint8(m_buf[5]);
            p.payload = m_buf.mid(6, qsizetype(len) - 1);
            m_buf.remove(0, 5 + qsizetype(len));
            if (p.proto == PROT_PACKED) {
                QByteArray z;
                const quint32 big = 16 * 1024 * 1024;
                for (int i = 3; i >= 0; --i) z.append(char((big >> (8 * i)) & 0xff));
                p.payload = qUncompress(z + p.payload);
                p.proto = PROT_EMULE;
            }
            got << p;
        }
    }
    bool open(quint16 port)
    {
        udp.bind(QHostAddress::LocalHost, 0);
        sock.connectToHost(QHostAddress::LocalHost, port);
        if (!sock.waitForConnected(5000)) return false;
        send(PROT_EDONKEY, OP_HELLO, helloBody(true));
        return waitPacket(PROT_EDONKEY, OP_HELLOANSWER, 5000) != nullptr;
    }
    // OP_HELLO (with the hash length first) or OP_HELLOANSWER
    QByteArray helloBody(bool hello) const
    {
        Writer w;
        if (hello) w.u8(16);
        w.hash16(userHash).u32(ipFromString(QStringLiteral("127.0.0.1"))).u16(listenPort);
        TagList tags;
        const quint32 misc1 = (4u << 24) | (quint32(dataComp) << 20) | (quint32(sx1) << 12) | (quint32(extReq) << 8) |
                              (multiPacket ? 2u : 0u);
        const quint32 misc2 = (sx2 ? (1u << 10) : 0u) | (1u << 4);
        tags << Tag::makeStr(CT_NAME, QStringLiteral("raw peer name"))
             << Tag::makeInt(CT_VERSION, 0x3c)
             << Tag::makeInt(CT_EMULE_UDPPORTS, quint32(udp.localPort()))
             << Tag::makeInt(CT_EMULE_MISCOPTIONS1, misc1)
             << Tag::makeInt(CT_EMULE_MISCOPTIONS2, misc2)
             << Tag::makeInt(CT_EMULE_VERSION, (0u << 24) | (0u << 17) | (50u << 10));
        writeTagList(w, tags, false);
        w.u32(0).u16(0);
        return w.take();
    }
    void send(quint8 proto, quint8 opcode, const QByteArray &payload) { sendOn(&sock, proto, opcode, payload); }
    static void sendOn(QTcpSocket *s, quint8 proto, quint8 opcode, const QByteArray &payload)
    {
        QByteArray d;
        d.append(char(proto));
        const quint32 len = quint32(payload.size() + 1);
        for (int i = 0; i < 4; ++i) d.append(char((len >> (8 * i)) & 0xff));
        d.append(char(opcode));
        d.append(payload);
        s->write(d);
        s->flush();
    }
    // the first packet of that kind not taken yet (taken: removed from `got`), or null after ms
    const Pkt *waitPacket(quint8 proto, quint8 opcode, int ms)
    {
        const Pkt *found = nullptr;
        waitFor([&] {
            for (int i = 0; i < got.size(); ++i)
                if (got[i].proto == proto && got[i].opcode == opcode) { m_taken = got.takeAt(i); found = &m_taken; return true; }
            return false;
        }, ms);
        return found;
    }
    bool sawPacket(quint8 proto, quint8 opcode) const
    {
        for (const Pkt &p : got) if (p.proto == proto && p.opcode == opcode) return true;
        return false;
    }
private:
    QByteArray m_buf;
    Pkt m_taken;
};

struct Node {
    QTemporaryDir dir;
    mxtest::MemSettings settings;
    mxtest::FileLibrary lib;
    mxtest::NullLimiter limiter;
    Ed2kPlugin plugin;
    QStringList log;
    Node()
    {
        for (const auto &kv : {std::pair<const char *, QVariant>{"ed2k/tcpPort", 0}, {"ed2k/udpPort", 0}, {"ed2k/autoConnect", false},
                               {"ed2k/autoUpdateServerList", false}, {"ed2k/udpPing", false}, {"ed2k/allowLan", true},
                               {"ed2k/obfuscation", false}, {"ed2k/compressUploads", false}})
            settings.setValue(QString::fromLatin1(kv.first), kv.second);
        QObject::connect(&plugin, &mx::NetworkPlugin::logMessage, &plugin, [this](const QString &m) { log << m; });
    }
    void start()
    {
        plugin.init(mxtest::makeContext(&settings, &lib, &limiter, dir.path()));
        plugin.start();
    }
    ~Node() { plugin.stop(); }
    Ed2kCore *core() { return plugin.core(); }
    QString logText() const { return log.join(QLatin1Char('\n')); }
};

QByteArray reqParts(const QByteArray &hash, qint64 a, qint64 b)
{
    Writer w;
    w.hash16(hash).u32(quint32(a)).u32(0).u32(0).u32(quint32(b)).u32(0).u32(0);
    return w.take();
}

} // namespace

class TstEd2kShare : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { Ed2kConnection::foldLoopbackForTests(true); }
    void fileStatusOfPartFile();        // 1d
    void sourceExchangeAnswered();      // 1b
    void hashsetComputedWhenMissing();  // B4
    void buddyLinkKeepsItsTimeout();    // B7
    void reaskThroughBuddy();           // B8
    void uploadStepsTraced();           // 4
    void aheadRequestsAnswered_data();  // r2 stall
    void aheadRequestsAnswered();       // r2 stall
    void silentSlotGivenBack();         // r2 stall
    void sourcesAskedPerClient();       // r2 item 4
    void largePartFileServed();         // r2 read error above 4 GiB
};

// 1d: a file still downloading. Its OP_FILESTATUS has the ed2k part count and one bit per verified part; with no
// verified part it must not be the count 0, which every eMule reads as "a complete source" (DownloadClient.cpp
// ProcessFileStatus: nED2KPartCount == 0 sets every part). A block of a part we do not have is not sent (eMule
// AddReqBlock drops it); one of a verified part is.
void TstEd2kShare::fileStatusOfPartFile()
{
    Node a;
    a.start();
    const QString path = makeFile(a.dir.filePath(QStringLiteral("part file.bin")), 3 * kPart + 5000, 11);
    // verified: half of part 0 only (e.g. AICH blocks or torrent pieces): no whole eD2k part yet
    mx::SharedFile f = a.lib.addPartial(path, {{0, kPart / 2}});
    a.core()->ensureDownload(QStringLiteral("dl"), f.hashes, f.size, f.name);
    RawPeer r('\x21');
    QVERIFY(r.open(a.core()->tcpPort()));
    Writer q;
    q.hash16(f.hashes.ed2k);
    r.send(PROT_EDONKEY, OP_SETREQFILEID, q.data());
    const Pkt *st = r.waitPacket(PROT_EDONKEY, OP_FILESTATUS, 5000);
    QVERIFY2(st, qPrintable(a.logText()));
    Reader s0(st->payload);
    s0.hash16();
    const quint16 n0 = s0.u16();
    QVERIFY2(n0 != 0, "a file with no verified part was announced as complete (part count 0)");
    QCOMPARE(int(n0), 4);
    QCOMPARE(s0.u8(), quint8(0));
    // parts 0 and 2 verified
    a.lib.setVerified(f.hashes.ed2k, {{0, kPart}, {2 * kPart, 3 * kPart}});
    RawPeer r2('\x22');
    QVERIFY(r2.open(a.core()->tcpPort()));
    r2.send(PROT_EDONKEY, OP_SETREQFILEID, q.data());
    st = r2.waitPacket(PROT_EDONKEY, OP_FILESTATUS, 5000);
    QVERIFY(st);
    Reader s1(st->payload);
    s1.hash16();
    QCOMPARE(int(s1.u16()), 4);
    QCOMPARE(s1.u8(), quint8(0x05));
    // a slot, then one block of part 1 (missing) and one of part 2 (verified)
    r2.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(r2.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000));
    r2.send(PROT_EDONKEY, OP_REQUESTPARTS, reqParts(f.hashes.ed2k, kPart, kPart + 10240));
    r2.send(PROT_EDONKEY, OP_REQUESTPARTS, reqParts(f.hashes.ed2k, 2 * kPart, 2 * kPart + 10240));
    const Pkt *data = r2.waitPacket(PROT_EDONKEY, OP_SENDINGPART, 10000);
    QVERIFY(data);
    Reader d(data->payload);
    d.hash16();
    QCOMPARE(qint64(d.u32()), 2 * kPart);
    QTest::qWait(300);
    QVERIFY(!r2.sawPacket(PROT_EDONKEY, OP_SENDINGPART));   // nothing of part 1 followed
}

// 1b: OP_REQUESTSOURCES2 for a file we download is answered with the sources we know that have parts (eMule
// CPartFile::CreateSrcInfoPacket: HighID only, at most 501, version min(asked, 4), the hybrid ID from version 3); for
// a complete file with the clients that download it from us (CKnownFile::CreateSrcInfoPacket: queued or uploading,
// HighID); a client may ask once in 40 minutes (SOURCECLIENTREASKS, CONNECTION_LATENCY) and only when it can (SX2, or
// SX1 version 2 and more).
void TstEd2kShare::sourceExchangeAnswered()
{
    Node a, b;
    a.start();
    b.start();
    const QString path = makeFile(b.dir.filePath(QStringLiteral("sx sample.bin")), 3 * kPart + 777, 21);
    const mx::SharedFile whole = b.lib.addFile(path);
    b.plugin.setSharedFiles(b.lib.sharedFiles());
    // A downloads it: has part 0, and B as a source
    const mx::SharedFile part = a.lib.addPartial(path, {{0, kPart}});
    a.core()->ensureDownload(QStringLiteral("dl"), part.hashes, part.size, part.name);
    bool okHash = false;
    a.core()->learnHashset(part.hashes.ed2k, mxtest::hashFile(path, &okHash).parts);
    QVERIFY(okHash);
    mx::SearchSource src;
    src.net = mx::Net::ED2K;
    src.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(b.core()->tcpPort()).arg(toHex(b.core()->userHash()));
    std::unique_ptr<mx::RangeSource> rs(a.plugin.openSource(QStringLiteral("dl"), part.hashes, part.size, src));
    QVERIFY(rs);
    rs->open();
    QVERIFY2(waitFor([&] { return rs->state() == mx::RangeSource::Ready || rs->state() == mx::RangeSource::Queued; }, 20000),
             qPrintable(rs->stateText()));
    // R asks A (a part file): B
    RawPeer r('\x31');
    QVERIFY(r.open(a.core()->tcpPort()));
    Writer q2;
    q2.u8(SOURCEEXCHANGE2_VERSION).u16(0).hash16(part.hashes.ed2k);
    r.send(PROT_EMULE, OP_REQUESTSOURCES2, q2.data());
    const Pkt *ans = r.waitPacket(PROT_EMULE, OP_ANSWERSOURCES2, 5000);
    QVERIFY2(ans, "OP_REQUESTSOURCES2 for a file we download was not answered");
    Reader x(ans->payload);
    QCOMPARE(x.u8(), quint8(4));
    QCOMPARE(x.hash16(), part.hashes.ed2k);
    QCOMPARE(int(x.u16()), 1);
    QCOMPARE(x.u32(), qbswap(ipFromString(QStringLiteral("127.0.0.1"))));   // version 3+: the hybrid ID
    QCOMPARE(x.u16(), b.core()->tcpPort());
    x.u32();
    x.u16();
    QCOMPARE(x.hash16(), b.core()->userHash());
    x.u8();
    QVERIFY(x.ok());
    QCOMPARE(x.remaining(), qsizetype(0));
    // the same client again at once: nothing (40 minutes between two answers)
    r.send(PROT_EMULE, OP_REQUESTSOURCES2, q2.data());
    QTest::qWait(1500);
    QVERIFY(!r.sawPacket(PROT_EMULE, OP_ANSWERSOURCES2));
    // a client without SX2 and with SX1 version 1 may not ask
    RawPeer old('\x32');
    old.sx2 = false;
    old.sx1 = 1;
    QVERIFY(old.open(a.core()->tcpPort()));
    Writer q1;
    q1.hash16(part.hashes.ed2k);
    old.send(PROT_EMULE, OP_REQUESTSOURCES, q1.data());
    QTest::qWait(1500);
    QVERIFY(!old.sawPacket(PROT_EMULE, OP_ANSWERSOURCES));
    // SX1 version 2 in a multi packet: answered as SX1 version 2 (no hybrid ID, no crypt byte)
    RawPeer sx1('\x33');
    sx1.sx2 = false;
    sx1.sx1 = 2;
    QVERIFY(sx1.open(a.core()->tcpPort()));
    Writer mp;
    mp.hash16(part.hashes.ed2k).u8(OP_REQUESTFILENAME).u16(0).u16(0).u8(OP_SETREQFILEID).u8(OP_REQUESTSOURCES);
    sx1.send(PROT_EMULE, OP_MULTIPACKET, mp.data());
    QVERIFY(sx1.waitPacket(PROT_EMULE, OP_MULTIPACKETANSWER, 5000));
    ans = sx1.waitPacket(PROT_EMULE, OP_ANSWERSOURCES, 5000);
    QVERIFY2(ans, "OP_REQUESTSOURCES in a multi packet was not answered");
    Reader y(ans->payload);
    QCOMPARE(y.hash16(), part.hashes.ed2k);
    QCOMPARE(int(y.u16()), 1);
    QCOMPARE(y.u32(), ipFromString(QStringLiteral("127.0.0.1")));
    QCOMPARE(y.u16(), b.core()->tcpPort());
    y.u32();
    y.u16();
    QCOMPARE(y.hash16(), b.core()->userHash());
    QCOMPARE(y.remaining(), qsizetype(0));
    // R asks B (a complete file): A, which downloads it from B and has part 0 (R said nothing of its parts)
    RawPeer r3('\x34');
    QVERIFY(r3.open(b.core()->tcpPort()));
    r3.send(PROT_EMULE, OP_REQUESTSOURCES2, q2.data());
    ans = r3.waitPacket(PROT_EMULE, OP_ANSWERSOURCES2, 5000);
    QVERIFY2(ans, "OP_REQUESTSOURCES2 for a complete shared file was not answered");
    Reader z(ans->payload);
    QCOMPARE(z.u8(), quint8(4));
    QCOMPARE(z.hash16(), whole.hashes.ed2k);
    QCOMPARE(int(z.u16()), 1);
    QCOMPARE(z.u32(), qbswap(ipFromString(QStringLiteral("127.0.0.1"))));
    QCOMPARE(z.u16(), a.core()->tcpPort());
    z.u32();
    z.u16();
    QCOMPARE(z.hash16(), a.core()->userHash());
    rs->close();
}

// B4: a library row with the file hash but without its part hashes (an old cache). eMule asks for the hashset before
// it asks for a slot; without an answer it never asks. The part hashes are computed from the file and checked against
// the file hash, then sent; when they cannot be (the file is gone), OP_FILEREQANSNOFIL says so.
void TstEd2kShare::hashsetComputedWhenMissing()
{
    Node a;
    a.start();
    const QString path = makeFile(a.dir.filePath(QStringLiteral("old row.bin")), 2 * kPart + 123, 31);
    const mx::SharedFile f = a.lib.addFile(path);
    bool okHash = false;
    const mxtest::Ed2kFileHash eh = mxtest::hashFile(path, &okHash);
    QVERIFY(okHash);
    a.lib.dropPartHashes(f.hashes.ed2k);
    QVERIFY(a.lib.ed2kPartHashes(f.hashes).isEmpty());
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    RawPeer r('\x41');
    QVERIFY(r.open(a.core()->tcpPort()));
    Writer q;
    q.hash16(f.hashes.ed2k);
    r.send(PROT_EDONKEY, OP_HASHSETREQUEST, q.data());
    const Pkt *hs = r.waitPacket(PROT_EDONKEY, OP_HASHSETANSWER, 20000);
    QVERIFY2(hs, "a hashset request for a row without part hashes was not answered");
    Reader x(hs->payload);
    QCOMPARE(x.hash16(), f.hashes.ed2k);
    QCOMPARE(int(x.u16()), eh.parts.size());
    for (const QByteArray &p : eh.parts) QCOMPARE(x.hash16(), p);
    // a second file whose data is gone: refused the eMule way, the client is not left waiting
    const QString gone = makeFile(a.dir.filePath(QStringLiteral("gone.bin")), kPart + 10, 32);
    const mx::SharedFile g = a.lib.addFile(gone);
    a.lib.dropPartHashes(g.hashes.ed2k);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    QVERIFY(QFile::remove(gone));
    Writer q2;
    q2.hash16(g.hashes.ed2k);
    r.send(PROT_EDONKEY, OP_HASHSETREQUEST, q2.data());
    const Pkt *no = r.waitPacket(PROT_EDONKEY, OP_FILEREQANSNOFIL, 20000);
    QVERIFY2(no, "a hashset that cannot be made was neither sent nor refused");
    QCOMPARE(no->payload, g.hashes.ed2k);
}

// B7: the connection to our Kad buddy is kept 30 minutes without traffic (the buddy pings every 10). A transfer on it
// set the timeout of a plain connection (45 s) when it ended, and the buddy link was closed 45 s later.
void TstEd2kShare::buddyLinkKeepsItsTimeout()
{
    Node a;
    a.start();
    auto *conn = new Ed2kConnection();
    PeerConnection pc(a.core(), conn, true);
    pc.setIdleTimeoutMs(30 * 60 * 1000);   // the Kad plugin, for the buddy link
    pc.setIdleTimeoutMs(120000);           // an upload session starts (UploadManager::startSession)
    pc.setIdleTimeoutMs(45000);            // and ends (UploadManager::endSession, Ed2kRangeSource)
    QCOMPARE(conn->idleTimeoutMs(), qint64(30 * 60 * 1000));
    auto *plain = new Ed2kConnection();
    PeerConnection other(a.core(), plain, true);
    other.setIdleTimeoutMs(120000);
    other.setIdleTimeoutMs(45000);
    QCOMPARE(plain->idleTimeoutMs(), qint64(45000));
}

// B8: a firewalled OctoMX with a Kad buddy. A downloader queued at us re-asks by UDP through the buddy
// (OP_REASKCALLBACKUDP), the buddy passes it on over TCP (OP_REASKCALLBACKTCP: the downloader's IP and UDP port, then
// what OP_REASKFILEPING holds) and we answer the downloader directly by UDP with OP_REASKACK and its queue rank
// (eMule ListenSocket.cpp). It was ignored: each re-ask of a queued downloader then cost a TCP callback.
void TstEd2kShare::reaskThroughBuddy()
{
    Node a;
    a.settings.setValue(QStringLiteral("ed2k/uploadSlots"), 1);
    a.start();
    const QString path = makeFile(a.dir.filePath(QStringLiteral("queued.bin")), kPart / 2, 41);
    const mx::SharedFile f = a.lib.addFile(path);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    Writer q;
    q.hash16(f.hashes.ed2k);
    RawPeer holder('\x51');
    QVERIFY(holder.open(a.core()->tcpPort()));
    holder.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(holder.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000));
    RawPeer queued('\x52');
    QVERIFY(queued.open(a.core()->tcpPort()));
    queued.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(queued.waitPacket(PROT_EMULE, OP_QUEUERANKING, 5000));
    // our buddy (on this computer, as the buddy link's address in LocalCaps)
    a.core()->caps().buddyIp = ipFromString(QStringLiteral("127.0.0.1"));
    a.core()->caps().buddyPort = 4672;
    RawPeer buddy('\x53');
    QVERIFY(buddy.open(a.core()->tcpPort()));
    Writer rq;
    rq.u32(ipFromString(QStringLiteral("127.0.0.1"))).u16(queued.udp.localPort()).hash16(f.hashes.ed2k).u16(0).u16(0);
    buddy.send(PROT_EMULE, OP_REASKCALLBACKTCP, rq.data());
    QVERIFY2(waitFor([&] { return queued.udp.hasPendingDatagrams(); }, 5000), "a re-ask through the buddy was not answered");
    const QByteArray dg = queued.udp.receiveDatagram().data();
    QCOMPARE(quint8(dg[0]), PROT_EMULE);
    QCOMPARE(quint8(dg[1]), quint8(OP_REASKACK));
    const QByteArray ackBody = dg.mid(2);
    Reader x(ackBody);
    QCOMPARE(int(x.u16()), 0);   // part status: a complete file (UDP version 4)
    QCOMPARE(int(x.u16()), 1);   // the queue rank
    // the same from a connection that is not our buddy: ignored
    a.core()->caps().buddyIp = ipFromString(QStringLiteral("192.0.2.9"));
    buddy.send(PROT_EMULE, OP_REASKCALLBACKTCP, rq.data());
    QTest::qWait(1000);
    QVERIFY(!queued.udp.hasPendingDatagrams());
}

// 4: one log line for each decisive step of an upload, none with the file's name, a path, an address, a user name or
// a whole hash (the file by the first 8 characters of its hash)
void TstEd2kShare::uploadStepsTraced()
{
    Node a;
    a.settings.setValue(QStringLiteral("ed2k/uploadSlots"), 1);
    a.start();
    const QString path = makeFile(a.dir.filePath(QStringLiteral("secret name of a file.bin")), 2 * kPart + 99, 51);
    const mx::SharedFile f = a.lib.addFile(path);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    const QString h8 = QString::fromLatin1(f.hashes.ed2k.toHex().left(8));
    Writer q;
    q.hash16(f.hashes.ed2k);
    RawPeer r('\x61');
    QVERIFY(r.open(a.core()->tcpPort()));
    Writer fr;
    fr.hash16(f.hashes.ed2k).u16(0).u16(0);
    r.send(PROT_EDONKEY, OP_REQUESTFILENAME, fr.data());
    QVERIFY(r.waitPacket(PROT_EDONKEY, OP_REQFILENAMEANSWER, 5000));
    r.send(PROT_EDONKEY, OP_HASHSETREQUEST, q.data());
    QVERIFY(r.waitPacket(PROT_EDONKEY, OP_HASHSETANSWER, 5000));
    r.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(r.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000));
    RawPeer w('\x62');
    QVERIFY(w.open(a.core()->tcpPort()));
    w.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(w.waitPacket(PROT_EMULE, OP_QUEUERANKING, 5000));
    r.send(PROT_EDONKEY, OP_REQUESTPARTS, reqParts(f.hashes.ed2k, 0, 30000));
    QVERIFY(waitFor([&] { int n = 0; for (const Pkt &p : r.got) n += p.opcode == OP_SENDINGPART; return n >= 3; }, 10000));
    r.send(PROT_EDONKEY, OP_CANCELTRANSFER, QByteArray());
    QVERIFY(waitFor([&] { return a.logText().contains(QStringLiteral("upload ended")); }, 5000));
    const QString all = a.logText();
    auto line = [&](const QString &what) {
        for (const QString &l : std::as_const(a.log)) if (l.contains(what)) return l;
        return QString();
    };
    const QStringList steps = {QStringLiteral("hello exchanged"), QStringLiteral("file request"), QStringLiteral("hashset sent"),
                               QStringLiteral("queue rank 1"), QStringLiteral("upload started"), QStringLiteral("upload ended")};
    for (const QString &s : steps) {
        const QString l = line(s);
        QVERIFY2(!l.isEmpty(), qPrintable(QStringLiteral("no line for \"%1\" in:\n%2").arg(s, all)));
        QVERIFY2(l.contains(h8) || s == QLatin1String("hello exchanged"), qPrintable(l));
        for (const QString &secret : {f.name, path, QStringLiteral("127.0.0.1"), QStringLiteral("raw peer name"),
                                      QString::fromLatin1(f.hashes.ed2k.toHex())})
            QVERIFY2(!l.contains(secret), qPrintable(l));
    }
    QVERIFY2(line(QStringLiteral("upload ended")).contains(QStringLiteral("30000 bytes")), qPrintable(line(QStringLiteral("upload ended"))));
    QVERIFY(line(QStringLiteral("upload ended")).contains(QStringLiteral("cancelled by the client")));
    // the counters the plugin hands out
    const UploadTrace &t = a.plugin.uploadTrace();
    // the slot the client cancelled goes to the one that was queued
    QVERIFY(waitFor([&] { return t.uploadsStarted == 2; }, 5000));
    const UploadCounts c = t.perFile.value(f.hashes.ed2k);
    QCOMPARE(c.sessions, quint64(2));
    QCOMPARE(c.bytes, quint64(30000));
    QCOMPARE(c.requests, quint64(1));   // OP_REQUESTFILENAME; the hashset and slot requests are not file requests
    QVERIFY(c.lastRequestMs > 0 && c.lastSessionMs >= c.lastRequestMs && c.lastBytesMs >= c.lastRequestMs);
    QCOMPARE(t.total.bytes, quint64(30000));
    QCOMPARE(t.handshakes, quint64(2));
    QCOMPARE(t.hashsetsAnswered, quint64(1));
    QCOMPARE(t.queueRanks, quint64(1));
    QCOMPARE(t.uploadsEnded, quint64(1));
}

// r2 (the upload stall seen with aMule 2.3.3): a downloader that asks three blocks ahead, the way aMule 2.3.3 does (each
// request repeats the blocks it still waits for, DownloadClient.cpp SendBlockRequests: "Why are unfinished blocks
// requested again") or eMule 0.50a does (only blocks not asked before), blocks of 180 KiB cut at the end of every part
// and of the file. Every byte asked for arrives,
// inside the block asked for, the compressed blocks whole (their last packet included), and the slot does not end
// while a block is pending.
void TstEd2kShare::aheadRequestsAnswered_data()
{
    QTest::addColumn<bool>("compressed");
    QTest::addColumn<bool>("repeat");   // aMule 2.3.3 asks again for what it still waits for; eMule 0.50a only for new blocks
    QTest::newRow("aMule plain") << false << true;
    QTest::newRow("aMule compressed") << true << true;
    QTest::newRow("eMule plain") << false << false;
    QTest::newRow("eMule compressed") << true << false;
}

void TstEd2kShare::aheadRequestsAnswered()
{
    QFETCH(bool, compressed);
    QFETCH(bool, repeat);
    Node a;
    a.settings.setValue(QStringLiteral("ed2k/compressUploads"), compressed);
    a.start();
    const qint64 size = kPart + 5 * EMBLOCKSIZE + 4321;
    QByteArray content(size, '\0');
    QRandomGenerator g(77);
    for (qint64 i = 0; i < size; ++i)   // compressible (about 1 in 3) when `compressed`, else random
        content[i] = compressed ? char((i / 7) % 251 ^ ((i % 97) == 0 ? g.generate() : 0)) : char(g.generate());
    const QString path = a.dir.filePath(compressed ? QStringLiteral("ubuntu-text.iso") : QStringLiteral("ubuntu-random.iso"));
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write(content), size);
    }
    const mx::SharedFile f = a.lib.addFile(path);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    const QByteArray hash = f.hashes.ed2k;

    struct Blk { qint64 start, end, have = 0; QByteArray packed; bool asked = false; };
    QList<Blk> todo, pending;
    for (qint64 p = 0; p * kPart < size; ++p)
        for (qint64 s = p * kPart, e = qMin(size, (p + 1) * kPart); s < e; s += EMBLOCKSIZE)
            todo.append({s, qMin(e, s + EMBLOCKSIZE), 0, QByteArray(), false});
    const int blocks = int(todo.size());
    RawPeer r('\x71');
    r.dataComp = compressed ? 1 : 0;
    QVERIFY(r.open(a.core()->tcpPort()));
    Writer q;
    q.hash16(hash);
    r.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(r.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000));
    int requests = 0;
    auto ask = [&] {
        while (pending.size() < 3 && !todo.isEmpty()) pending.append(todo.takeFirst());
        QList<Blk *> list;
        for (Blk &b : pending) if (repeat || !b.asked) { list << &b; b.asked = true; }
        Writer w;
        w.hash16(hash);
        for (int i = 0; i < 3; ++i) w.u32(i < list.size() ? quint32(list[i]->start) : 0u);
        for (int i = 0; i < 3; ++i) w.u32(i < list.size() ? quint32(list[i]->end) : 0u);
        r.send(PROT_EDONKEY, OP_REQUESTPARTS, w.data());
        ++requests;
    };
    ask();
    QByteArray got(size, '\0');
    QString fault;
    const bool done = waitFor([&] {
        while (!r.got.isEmpty() && fault.isEmpty()) {
            const Pkt p = r.got.takeFirst();
            const bool plain = p.proto == PROT_EDONKEY && p.opcode == OP_SENDINGPART;
            const bool packed = p.proto == PROT_EMULE && p.opcode == OP_COMPRESSEDPART;
            if (p.opcode == OP_OUTOFPARTREQS) { fault = QStringLiteral("OP_OUTOFPARTREQS with %1 blocks pending").arg(pending.size()); break; }
            if (!plain && !packed) continue;
            Reader d(p.payload);
            if (d.hash16() != hash) { fault = QStringLiteral("wrong file"); break; }
            const qint64 s = d.u32();
            const qint64 e = plain ? qint64(d.u32()) : 0;
            const quint32 packedTotal = packed ? d.u32() : 0;
            const QByteArray data = p.payload.mid(24);   // hash, start, end or packed size
            int bi = -1;
            for (int i = 0; i < pending.size(); ++i)
                if (plain ? (s >= pending[i].start && e <= pending[i].end) : s == pending[i].start) bi = i;
            if (bi < 0) { fault = QStringLiteral("data %1 not in a pending block").arg(s); break; }
            Blk &b = pending[bi];
            if (plain) {
                if (data.size() != e - s) { fault = QStringLiteral("packet size"); break; }
                got.replace(s, data.size(), data);
                b.have += data.size();
            } else {
                b.packed += data;
                if (b.packed.size() > qsizetype(packedTotal)) { fault = QStringLiteral("more packed bytes than announced"); break; }
                if (b.packed.size() == qsizetype(packedTotal)) {
                    QByteArray z;
                    const quint32 n = quint32(b.end - b.start);
                    for (int i = 3; i >= 0; --i) z.append(char((n >> (8 * i)) & 0xff));
                    const QByteArray raw = qUncompress(z + b.packed);
                    if (raw.size() != b.end - b.start) { fault = QStringLiteral("block %1 inflates to %2 bytes").arg(b.start).arg(raw.size()); break; }
                    got.replace(b.start, raw.size(), raw);
                    b.have = raw.size();
                }
            }
            if (b.have == b.end - b.start) {
                pending.removeAt(bi);
                if (!pending.isEmpty() || !todo.isEmpty()) ask();
            }
        }
        return !fault.isEmpty() || (pending.isEmpty() && todo.isEmpty());
    }, 60000);
    QVERIFY2(fault.isEmpty(), qPrintable(fault + QLatin1Char('\n') + a.logText()));
    QVERIFY2(done, qPrintable(QStringLiteral("%1 blocks still pending, %2 to ask, %3 requests sent\n%4")
                                  .arg(pending.size()).arg(todo.size()).arg(requests).arg(a.logText())));
    QVERIFY(got == content);
    QCOMPARE(requests, blocks);   // one request, then one after every block but the last
    QVERIFY2(!a.logText().contains(QStringLiteral("upload ended")), qPrintable(a.logText()));
    if (compressed) QVERIFY(a.core()->uploads()->packedBlocks() > 0);
}

// r2: a slot whose client got all it asked for and asks for nothing more is given back the eMule way: the log names
// the last ranges asked and sent (numbers only), the client gets OP_OUTOFPARTREQS, the connection is closed (aMule
// 2.3.3 may have stopped reading it), the client stays queued and is offered a slot again on a new connection, not
// before the hold (the client's own block timeout), at once when it asks itself.
void TstEd2kShare::silentSlotGivenBack()
{
    UploadManager::setNoRequestTimesForTests(1500, 3000);
    auto restore = qScopeGuard([] { UploadManager::setNoRequestTimesForTests(45000, 90000); });
    Node a;
    a.start();
    const QString path = makeFile(a.dir.filePath(QStringLiteral("debian-sample.iso")), kPart + 99, 81);
    const mx::SharedFile f = a.lib.addFile(path);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    QTcpServer back;   // where the client takes connections (HighID)
    QVERIFY(back.listen(QHostAddress::LocalHost, 0));
    RawPeer r('\x72');
    r.listenPort = back.serverPort();
    QVERIFY(r.open(a.core()->tcpPort()));
    Writer q;
    q.hash16(f.hashes.ed2k);
    r.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(r.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000));
    r.send(PROT_EDONKEY, OP_REQUESTPARTS, reqParts(f.hashes.ed2k, 0, 20480));
    QVERIFY(r.waitPacket(PROT_EDONKEY, OP_SENDINGPART, 5000));
    // asks for nothing more
    QVERIFY2(r.waitPacket(PROT_EDONKEY, OP_OUTOFPARTREQS, 6000), qPrintable(a.logText()));
    QElapsedTimer sinceEnd;
    sinceEnd.start();
    QVERIFY(waitFor([&] { return r.sock.state() == QAbstractSocket::UnconnectedState; }, 8000));
    QString line;
    for (const QString &l : std::as_const(a.log)) if (l.contains(QStringLiteral("no requests for"))) line = l;
    QVERIFY2(line.contains(QStringLiteral("last asked 0-20480")) && line.contains(QStringLiteral("last sent 0-20480")),
             qPrintable(a.logText()));
    QVERIFY2(!line.contains(QStringLiteral("127.0.0.1")) && !line.contains(QString::fromLatin1(f.hashes.ed2k.toHex())), qPrintable(line));
    QCOMPARE(a.core()->uploads()->queueLength(), 1);   // still queued
    // no new slot before the hold, then one on a connection of ours
    QVERIFY(waitFor([&] { return back.hasPendingConnections(); }, 10000));
    QVERIFY2(sinceEnd.elapsed() >= 2500, qPrintable(QString::number(sinceEnd.elapsed())));
    std::unique_ptr<QTcpSocket> in(back.nextPendingConnection());
    RawPeer answer('\x72');
    QObject::connect(in.get(), &QTcpSocket::readyRead, &answer, [&] { answer.take(in.get()); });
    answer.take(in.get());   // what came before the connect
    QVERIFY(answer.waitPacket(PROT_EDONKEY, OP_HELLO, 5000));
    RawPeer::sendOn(in.get(), PROT_EDONKEY, OP_HELLOANSWER, r.helloBody(false));
    QVERIFY2(answer.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000), qPrintable(a.logText()));
    in->abort();
    QVERIFY(waitFor([&] { return a.logText().count(QStringLiteral("upload ended")) == 2; }, 5000));

    // a client that asks again itself during the hold gets its slot at once
    RawPeer r2('\x73');
    QVERIFY(r2.open(a.core()->tcpPort()));
    r2.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(r2.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000));
    QVERIFY(r2.waitPacket(PROT_EDONKEY, OP_OUTOFPARTREQS, 6000));   // asked for nothing
    RawPeer r3('\x73');   // the same client, a new connection, within the hold
    QVERIFY(waitFor([&] { return r2.sock.state() == QAbstractSocket::UnconnectedState; }, 8000));
    QVERIFY(r3.open(a.core()->tcpPort()));
    QElapsedTimer t;
    t.start();
    r3.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(r3.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 2000));
    QVERIFY(t.elapsed() < 2000);
}

// r2 item 4: eMule and aMule answer a client's OP_REQUESTSOURCES(2) once in 40 minutes (a rare part file) or 160, per
// CLIENT whatever the file (ListenSocket.cpp / ClientTCPSocket.cpp: SetLastSrcReqTime of the client); what comes
// earlier is not answered. We download three files from one client: it is asked once, not once per file.
void TstEd2kShare::sourcesAskedPerClient()
{
    QTcpServer up;
    QVERIFY(up.listen(QHostAddress::LocalHost));
    RawPeer peer('\x61');
    peer.listenPort = up.serverPort();
    int connections = 0, sourceAsks = 0, fileRequests = 0;
    QString unread;
    std::vector<std::unique_ptr<QTcpSocket>> conns;
    std::vector<std::unique_ptr<RawPeer>> readers;
    // the opcodes of a file request multi packet (DownloadClient.cpp SendFileRequest): OP_REQUESTFILENAME with our
    // part status (u16 count, the bits) and u16 complete sources, OP_SETREQFILEID, OP_REQUESTSOURCES2 with version u8
    // and options u16, OP_AICHFILEHASHREQ
    auto countAsks = [&](const Pkt &p) {
        Reader r(p.payload);
        r.skip(16 + (p.opcode == OP_MULTIPACKET_EXT ? 8 : 0));
        while (r.ok() && r.remaining() > 0) {
            const quint8 op = r.u8();
            if (op == OP_REQUESTFILENAME) {
                const int n = r.u16();
                r.skip((n + 7) / 8 + 2);
            } else if (op == OP_REQUESTSOURCES2) {
                ++sourceAsks;
                r.skip(3);
            } else if (op == OP_REQUESTSOURCES) {
                ++sourceAsks;
            } else if (op != OP_SETREQFILEID && op != OP_AICHFILEHASHREQ) {
                unread = QStringLiteral("unknown opcode %1 in a file request").arg(op);
                return;
            }
        }
    };
    QObject::connect(&up, &QTcpServer::newConnection, &up, [&] {
        while (QTcpSocket *raw = up.nextPendingConnection()) {
            ++connections;
            conns.emplace_back(raw);
            readers.push_back(std::make_unique<RawPeer>('\x61'));
            RawPeer *rp = readers.back().get();
            auto read = [&, raw, rp] {
                rp->take(raw);
                while (!rp->got.isEmpty()) {
                    const Pkt p = rp->got.takeFirst();
                    if (p.proto == PROT_EDONKEY && p.opcode == OP_HELLO) RawPeer::sendOn(raw, PROT_EDONKEY, OP_HELLOANSWER, peer.helloBody(false));
                    if (p.proto == PROT_EMULE && (p.opcode == OP_REQUESTSOURCES2 || p.opcode == OP_REQUESTSOURCES)) ++sourceAsks;
                    if (p.proto == PROT_EMULE && (p.opcode == OP_MULTIPACKET || p.opcode == OP_MULTIPACKET_EXT)) {
                        ++fileRequests;
                        countAsks(p);
                    }
                }
            };
            QObject::connect(raw, &QTcpSocket::readyRead, rp, read);
            read();
        }
    });
    Node b;
    b.start();
    QVERIFY(waitFor([&] { return b.core()->tcpPort() != 0; }, 5000));
    std::vector<std::unique_ptr<mx::RangeSource>> sources;
    for (int k = 0; k < 3; ++k) {
        mx::FileHashes h;
        h.ed2k = QByteArray(16, char(0x70 + k));
        mx::SearchSource src;
        src.net = mx::Net::ED2K;
        src.user.address = QStringLiteral("127.0.0.1:%1").arg(up.serverPort());
        const QString id = QStringLiteral("dl%1").arg(k);
        b.core()->ensureDownload(id, h, 3000000, QStringLiteral("debian-sample-%1.iso").arg(k));
        sources.emplace_back(b.plugin.openSource(id, h, 3000000, src));
        QVERIFY(sources.back());
        sources.back()->open();
    }
    QVERIFY2(waitFor([&] { return fileRequests >= 3; }, 15000),
             qPrintable(QStringLiteral("file requests %1, connections %2").arg(fileRequests).arg(connections)));
    QTest::qWait(500);
    QVERIFY2(unread.isEmpty(), qPrintable(unread));
    QCOMPARE(sourceAsks, 1);
    sources.clear();
}

// r2: a part file larger than 4 GiB (sparse) whose parts are whole, half-written (the first and the last MiB verified, as
// finer units of the download make it) or missing. Released 6.01 called a part available when its first and last bytes
// were readable, so a half-written part was offered, asked for and its first unverified block ended the upload with
// "read error". Now: OP_FILESTATUS has only the whole parts, blocks of the others are not served (eMule drops them
// silently), every block of a whole part arrives whole and right (the 64-bit opcodes from 4 GiB on, also a block that
// crosses 4 GiB), and the upload goes on. A read that fails after the block was taken (the engine's verified set
// shrank meanwhile) ends the slot the eMule way: OP_OUTOFPARTREQS, the client stays queued.
void TstEd2kShare::largePartFileServed()
{
    Node a;
    a.start();
    const qint64 four = qint64(1) << 32;
    const qint64 size = 446 * kPart + 777;   // 447 parts, the last one 777 bytes, all above 4 GiB from part 441 on
    QVERIFY(size > four);
    const QString path = a.dir.filePath(QStringLiteral("ubuntu-large-sample.iso"));
    auto byteAt = [](qint64 i) { return char(quint32(i * 2654435761LL) >> 24); };
    struct Blk { qint64 start, end; };
    const qint64 p3 = 3 * kPart, p441 = 441 * kPart, p444 = 444 * kPart, p446 = 446 * kPart;
    // the blocks asked for: whole parts 3, 441 (block 26 crosses 4 GiB) and 446; half-written part 444 (a block inside
    // its verified first MiB, one in the middle); part 0, not there at all
    const QList<Blk> good = {{p3, p3 + EMBLOCKSIZE}, {p3 + EMBLOCKSIZE, p3 + 2 * EMBLOCKSIZE},
                             {p441 + 25 * EMBLOCKSIZE, p441 + 26 * EMBLOCKSIZE}, {p441 + 26 * EMBLOCKSIZE, p441 + 27 * EMBLOCKSIZE},
                             {p441 + 27 * EMBLOCKSIZE, p441 + 28 * EMBLOCKSIZE}, {p446, size}};
    const QList<Blk> bad = {{p444, p444 + EMBLOCKSIZE}, {p444 + 20 * EMBLOCKSIZE, p444 + 21 * EMBLOCKSIZE}, {0, EMBLOCKSIZE}};
    QVERIFY(good[3].start < four && good[3].end > four);
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QVERIFY(f.resize(size));   // sparse: only the blocks below are written
        for (const Blk &b : good + bad) {
            QByteArray d(b.end - b.start, '\0');
            for (qint64 i = 0; i < d.size(); ++i) d[i] = byteAt(b.start + i);
            QVERIFY(f.seek(b.start));
            QCOMPARE(f.write(d), d.size());
        }
    }
    const QByteArray hash = QByteArray::fromHex("5a1e5a1e5a1e5a1e5a1e5a1e5a1e5a1e");
    const QList<QPair<qint64, qint64>> verified = {{p3, p3 + kPart}, {p441, p441 + kPart}, {p444, p444 + (1 << 20)},
                                                   {p444 + kPart - (1 << 20), p444 + kPart}, {p446, size}};
    const mx::SharedFile f = a.lib.addPartialAs(path, hash, verified);
    QCOMPARE(f.size, size);
    a.core()->ensureDownload(QStringLiteral("large"), f.hashes, size, f.name);

    RawPeer r('\x74');
    QVERIFY(r.open(a.core()->tcpPort()));
    Writer q;
    q.hash16(hash);
    r.send(PROT_EDONKEY, OP_SETREQFILEID, q.data());
    const Pkt *st = r.waitPacket(PROT_EDONKEY, OP_FILESTATUS, 5000);
    QVERIFY2(st, qPrintable(a.logText()));
    {
        Reader x(st->payload);
        QCOMPARE(x.hash16(), hash);
        const int n = x.u16();
        QCOMPARE(n, ed2kPartCount(size));
        const QByteArray bits = x.bytes((n + 7) / 8);
        QList<int> have;
        for (int i = 0; i < n; ++i) if ((quint8(bits[i / 8]) >> (i % 8)) & 1) have << i;
        QCOMPARE(have, (QList<int>{3, 441, 446}));
    }
    r.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(r.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000));
    // as aMule asks: 32 bits while every range fits, else OP_REQUESTPARTS_I64; three ranges a request
    auto ask = [&](const QList<Blk> &l) {
        bool large = false;
        for (const Blk &b : l) large = large || b.end > 0xFFFFFFFFLL;
        Writer w;
        w.hash16(hash);
        for (int i = 0; i < 3; ++i) { const qint64 v = i < l.size() ? l[i].start : 0; if (large) w.u64(quint64(v)); else w.u32(quint32(v)); }
        for (int i = 0; i < 3; ++i) { const qint64 v = i < l.size() ? l[i].end : 0; if (large) w.u64(quint64(v)); else w.u32(quint32(v)); }
        if (large) r.send(PROT_EMULE, OP_REQUESTPARTS_I64, w.data());
        else r.send(PROT_EDONKEY, OP_REQUESTPARTS, w.data());
    };
    ask({good[0], good[1], bad[2]});
    ask({bad[0], good[2], bad[1]});
    ask({good[3], good[4], good[5]});
    QHash<qint64, qint64> got;   // block start -> bytes
    QString fault;
    const bool done = waitFor([&] {
        while (!r.got.isEmpty() && fault.isEmpty()) {
            const Pkt p = r.got.takeFirst();
            const bool plain = p.proto == PROT_EDONKEY && p.opcode == OP_SENDINGPART;
            const bool wide = p.proto == PROT_EMULE && p.opcode == OP_SENDINGPART_I64;
            if (p.opcode == OP_OUTOFPARTREQS) { fault = QStringLiteral("OP_OUTOFPARTREQS"); break; }
            if (!plain && !wide) continue;
            Reader d(p.payload);
            if (d.hash16() != hash) { fault = QStringLiteral("wrong file"); break; }
            const qint64 s = wide ? qint64(d.u64()) : qint64(d.u32());
            const qint64 e = wide ? qint64(d.u64()) : qint64(d.u32());
            // the 64-bit opcode for a packet that ends above 4 GiB, the 32-bit one below (eMule: per packet)
            if (wide != (e > 0xFFFFFFFFLL)) { fault = QStringLiteral("%1-%2 with the wrong opcode").arg(s).arg(e); break; }
            const QByteArray data = d.rest();
            if (data.size() != e - s) { fault = QStringLiteral("%1-%2: %3 bytes").arg(s).arg(e).arg(data.size()); break; }
            for (qint64 i = 0; i < data.size(); ++i)
                if (data[i] != byteAt(s + i)) { fault = QStringLiteral("wrong byte at %1").arg(s + i); break; }
            int bi = -1;
            for (int i = 0; i < good.size(); ++i) if (s >= good[i].start && e <= good[i].end) bi = i;
            if (bi < 0) { fault = QStringLiteral("data %1-%2 of a part that is not whole").arg(s).arg(e); break; }
            got[good[bi].start] += data.size();
        }
        qint64 all = 0;
        for (qint64 v : std::as_const(got)) all += v;
        qint64 want = 0;
        for (const Blk &b : good) want += b.end - b.start;
        return !fault.isEmpty() || all == want;
    }, 30000);
    QVERIFY2(fault.isEmpty(), qPrintable(fault + QLatin1Char('\n') + a.logText()));
    QVERIFY2(done, qPrintable(a.logText()));
    QTest::qWait(500);
    QVERIFY2(r.got.isEmpty() || !r.sawPacket(PROT_EDONKEY, OP_SENDINGPART), "more data than asked for");
    QVERIFY2(!a.logText().contains(QStringLiteral("upload ended")), qPrintable(a.logText()));

    // the verified set shrinks after a block was taken: the slot ends the eMule way, the client stays queued
    a.lib.failReads(hash, true);
    ask({{p3 + 2 * EMBLOCKSIZE, p3 + 3 * EMBLOCKSIZE}});
    QVERIFY2(r.waitPacket(PROT_EDONKEY, OP_OUTOFPARTREQS, 5000), qPrintable(a.logText()));
    QVERIFY2(a.logText().contains(QStringLiteral("(read error at %1-%2)").arg(p3 + 2 * EMBLOCKSIZE).arg(p3 + 3 * EMBLOCKSIZE)),
             qPrintable(a.logText()));
    QCOMPARE(a.core()->uploads()->queueLength(), 1);
    // it asks again: a slot at once, and the data now that it can be read
    a.lib.failReads(hash, false);
    r.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(r.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000));
    ask({{p3 + 2 * EMBLOCKSIZE, p3 + 3 * EMBLOCKSIZE}});
    QVERIFY2(r.waitPacket(PROT_EDONKEY, OP_SENDINGPART, 5000), qPrintable(a.logText()));
}

QTEST_GUILESS_MAIN(TstEd2kShare)
#include "tst_ed2k_share.moc"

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
//  * every decisive step of an upload leaves one log line without names, paths, addresses or whole hashes;
//  * [aich-615] OP_AICHREQUEST is answered with the recovery data of the part (checked as a downloader reads it), or
//    with eMule's "not available", within limits and off the main thread; an AICH root from sources is trusted by
//    eMule's rule (10 networks of /20, 92 percent), the root a download came with at once.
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
#include "../hash/aich_recovery_check.h"
#include "emule_aich_ref.h"   // [rev-aich-615]
#include "mxhash/aich.h"
#include "mxhash/ed2k.h"   // [aich-616]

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
    quint8 aichVersion = 0;      // [aich-615] what the hello says of AICH (eMule: 1)
    QString bindAddress;         // [aich-615] r2 another loopback address to connect from (127.0.0.2 ...), empty: 127.0.0.1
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
        if (!bindAddress.isEmpty() && !sock.bind(QHostAddress(bindAddress), 0)) return false;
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
        const quint32 misc1 = (quint32(aichVersion & 0x07) << 29) | (4u << 24) | (quint32(dataComp) << 20) | (quint32(sx1) << 12) | (quint32(extReq) << 8) |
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

// [aich-615] OP_AICHREQUEST as eMule sends it (DownloadClient.cpp SendAICHRequest) and OP_AICHANSWER as it reads it
// (ProcessAICHAnswer, SHAHashSet.cpp ReadRecoveryData): 16 bytes alone is "not available"
QByteArray aichRequest(const QByteArray &hash, int part, const QByteArray &root)
{
    Writer w;
    w.hash16(hash).u16(quint16(part)).bytes(root);
    return w.take();
}
struct AichAnswer {
    bool ok = false, notAvailable = false, wide = false;
    QByteArray hash, root;
    int part = -1;
    QList<aichcheck::Hash> hashes;
};
AichAnswer readAichAnswer(const QByteArray &payload)
{
    AichAnswer a;
    Reader r(payload);
    a.hash = r.hash16();
    if (payload.size() == 16) { a.ok = a.notAvailable = true; return a; }
    a.part = r.u16();
    a.root = r.bytes(20);
    const int n16 = r.u16();
    for (int i = 0; i < n16 && r.ok(); ++i) {
        const quint32 ident = r.u16();
        a.hashes << aichcheck::Hash{ident, r.bytes(20)};
    }
    const int n32 = r.u16();
    if (n16 == 0) {
        a.wide = true;
        for (int i = 0; i < n32 && r.ok(); ++i) {
            const quint32 ident = r.u32();
            a.hashes << aichcheck::Hash{ident, r.bytes(20)};
        }
    } else if (n32 != 0) {
        return a;
    }
    a.ok = r.ok() && r.remaining() == 0 && !a.hashes.isEmpty();
    return a;
}
// the block hashes of one part of a file on disk
QList<QByteArray> fileBlocks(const QString &path, qint64 part)
{
    QFile f(path);
    QList<QByteArray> out;
    if (!f.open(QIODevice::ReadOnly) || !f.seek(part * kPart)) return out;
    const QByteArray d = f.read(kPart);
    for (qint64 at = 0; at < d.size(); at += EMBLOCKSIZE)
        out << QCryptographicHash::hash(d.mid(at, EMBLOCKSIZE), QCryptographicHash::Sha1);
    return out;
}
// an address of network k (0..31) of the /15 for benchmarks (RFC 2544), each its own /20; host picks one in it
quint32 benchIp(int k, int host = 1)
{
    return ipFromString(QStringLiteral("198.%1.%2.%3").arg(18 + k / 16).arg((k % 16) * 16 + host / 250).arg(1 + host % 250));
}

// [aich-615] r2 one loopback address asks for many parts in the rows that check answers, not limits: the limits per
// address and per minute raised for the row, the defaults back at its end
auto aichLimitsRaised()
{
    UploadManager::setAichLimitsForTests(1 << 20, 1 << 20);
    return qScopeGuard([] { UploadManager::setAichLimitsForTests(UploadManager::kAichPerIp, UploadManager::kAichPerMinute); });
}
// [aich-615] r2 whether this system lets a socket connect from another loopback address (Linux: 127.0.0.0/8 is local;
// macOS: only 127.0.0.1 unless aliased)
bool loopbackBindable(const QString &addr)
{
    QTcpSocket s;
    return s.bind(QHostAddress(addr), 0);
}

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
    void aichRecoveryAnswered();        // [aich-615]
    void aichRecoveryLargeFile();       // [aich-615]
    void aichRequestRefused();          // [aich-615]
    void aichRequestLimits();           // [aich-615]
    void aichAnswersKept();             // [aich-615] r2
    void aichReadOffMainThread();       // [aich-615]
    void aichDuringUpload();            // [aich-615]
    void aichTrustRule();               // [aich-615]
    void aichNobodyVotes();             // [aich-615]
    void revAichWireEmule();            // [rev-aich-615] reviewer
    void revAichRandomFiles();          // [rev-aich-615] reviewer
    void revAichDiskRate();             // [rev-aich-615] reviewer
    void revAichDisconnectStorm();      // [rev-aich-615] reviewer
    void revAichQuitWhileReading();     // [rev-aich-615] reviewer
    void revAichContentSwap();          // [rev-aich-615] reviewer
    void revAichTrustBytes();           // [rev-aich-615] reviewer
    void revAichHintBlocksVotes();      // [rev-aich-615] reviewer
    void revR2ManyHashesOneIp();        // [rev-aich-615] r2 reviewer
    void revR2WaiterPile();             // [rev-aich-615] r2 reviewer
    void revR2FirstWaiterGone();        // [rev-aich-615] r2 reviewer
    void revR2QuitBlockedRead();        // [rev-aich-615] r2 reviewer
    void aichRecoveryAskedOfOctoMx();   // [aich-616]
    void aichRecoveryAnswersChecked();  // [aich-616]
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
// [kad-616] r5 on one connection, one file at a time as eMule (the three sources start together: one dials, the others
// wait for that connection, Ed2kCore::connectingPeer); the client has none of the files, so each source's answer hands
// the connection to the next one. Before, each source made a connection of its own.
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
                        RawPeer::sendOn(raw, PROT_EDONKEY, OP_FILEREQANSNOFIL, p.payload.left(16));   // r5 the next file's turn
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
    QCOMPARE(connections, 1);   // r5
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

// [aich-615] a raw client asks for the recovery data of a part (OP_AICHREQUEST) and checks the answer as an eMule
// downloader would: the identifiers and their count are those of the asked part, the hashes lead to the file's root,
// and the part's block hashes are those of the bytes on disk. The first, a middle and the last part, a file of exactly
// one part, a file of one part of four blocks, a last part shorter than one block (eMule has nothing for it: "not
// available"), a last part of four blocks; asked again, the same answer.
void TstEd2kShare::aichRecoveryAnswered()
{
    const auto limits = aichLimitsRaised();   // [aich-615] r2 one address asks for many parts
    Node a;
    a.start();
    struct Case { qint64 size; QList<int> parts; QList<int> none; };
    const QList<Case> cases = {{3 * EMBLOCKSIZE + 5, {0}, {1}},
                               {kPart, {0}, {1}},
                               {2 * kPart + 1000, {0, 1}, {2}},
                               {2 * kPart + 3 * EMBLOCKSIZE + 5, {0, 2}, {3}}};
    QList<mx::SharedFile> files;
    for (int i = 0; i < cases.size(); ++i) {
        const QString path = makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 0%1.bin").arg(i + 1)), cases[i].size, 400 + i);
        QVERIFY(!path.isEmpty());
        files << a.lib.addFile(path, true);
        QCOMPARE(files.last().hashes.aich.size(), 20);
    }
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    RawPeer r('\x75');
    r.aichVersion = 1;
    QVERIFY(r.open(a.core()->tcpPort()));
    int answered = 0, refused = 0;
    for (int i = 0; i < cases.size(); ++i) {
        const mx::SharedFile &f = files[i];
        for (int part : cases[i].parts) {
            r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, part, f.hashes.aich));
            const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
            QVERIFY2(p, qPrintable(a.logText()));
            const AichAnswer x = readAichAnswer(p->payload);
            QVERIFY2(x.ok && !x.notAvailable, qPrintable(QStringLiteral("size %1 part %2\n%3").arg(f.size).arg(part).arg(a.logText())));
            QCOMPARE(x.hash, f.hashes.ed2k);
            QCOMPARE(x.part, part);
            QCOMPARE(x.root, f.hashes.aich);
            QVERIFY(!x.wide);   // below 4 GiB: 16-bit identifiers
            QList<QByteArray> leaves;
            QCOMPARE(aichcheck::rootFrom(f.size, part, x.hashes, &leaves), f.hashes.aich);
            QCOMPARE(leaves, fileBlocks(f.path, part));
            ++answered;
            // asked again: the same bytes (kept, not computed again)
            const qint64 readBefore = a.lib.bytesRead();
            const QByteArray first = p->payload;
            r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, part, f.hashes.aich));
            const Pkt *again = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
            QVERIFY(again);
            QCOMPARE(again->payload, first);
            QCOMPARE(a.lib.bytesRead(), readBefore);
            ++answered;
        }
        for (int part : cases[i].none) {
            r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, part, f.hashes.aich));
            const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
            QVERIFY(p);
            QCOMPARE(p->payload, f.hashes.ed2k);   // eMule's "not available": the file hash alone
            ++refused;
        }
    }
    QTest::qWait(200);
    QVERIFY(!r.sawPacket(PROT_EMULE, OP_AICHANSWER));   // one answer per request, never more
    QCOMPARE(a.core()->trace().aichAnswered, quint64(answered));
    QCOMPARE(a.core()->trace().aichRefused, quint64(refused));
    QVERIFY2(a.logText().contains(QStringLiteral("AICH recovery data of part 0 sent")), qPrintable(a.logText()));
}

// [aich-615] a file over 4 GiB (sparse, its AICH built from the block hashes of what is on disk, no hashing of 4 GiB):
// the 32-bit identifier form (<0 u16><count u16>(<ident u32><hash 20>)*), first, middle and last part
void TstEd2kShare::aichRecoveryLargeFile()
{
    const auto limits = aichLimitsRaised();   // [aich-615] r2 one address asks for many parts
    Node a;
    a.start();
    const qint64 size = 441 * kPart + kPart / 2 + 7;   // 442 parts, above OLD_MAX_FILE_SIZE (441 parts)
    QVERIFY(size > OLD_MAX_FILE_SIZE);
    const QString path = a.dir.filePath(QStringLiteral("Sample Show - Episode 05.bin"));
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        QVERIFY(f.resize(size));   // sparse: only part 0's first MiB and the last part are written
        QRandomGenerator g(441);
        for (const auto &w : {std::pair<qint64, qint64>{0, 1 << 20}, {441 * kPart, size}}) {
            QByteArray d(w.second - w.first, '\0');
            for (qint64 i = 0; i < d.size(); ++i) d[i] = char(g.generate());
            QVERIFY(f.seek(w.first));
            QCOMPARE(f.write(d), d.size());
        }
    }
    const QList<QByteArray> zeroPart = fileBlocks(path, 1);   // every part but 0 and 441 holds only zeros
    QCOMPARE(zeroPart.size(), 53);
    QList<QList<QByteArray>> blocksPerPart;
    for (int p = 0; p < 442; ++p) blocksPerPart << (p == 0 || p == 441 ? fileBlocks(path, p) : zeroPart);
    QList<QByteArray> parts;
    const QByteArray root = mx::hash::AichHasher::rootFromBlocks(blocksPerPart, size, &parts);
    QCOMPARE(root.size(), 20);
    const QByteArray hash = QByteArray::fromHex("a1c4a1c4a1c4a1c4a1c4a1c4a1c4a1c4");
    a.lib.addFileAs(path, hash, root, parts);
    RawPeer r('\x76');
    QVERIFY(r.open(a.core()->tcpPort()));
    for (int part : {0, 220, 440, 441}) {
        r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(hash, part, root));
        const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 15000);
        QVERIFY2(p, qPrintable(a.logText()));
        const AichAnswer x = readAichAnswer(p->payload);
        QVERIFY2(x.ok && !x.notAvailable && x.wide, qPrintable(QStringLiteral("part %1\n%2").arg(part).arg(a.logText())));
        QCOMPARE(x.part, part);
        QList<QByteArray> leaves;
        QCOMPARE(aichcheck::rootFrom(size, part, x.hashes, &leaves), root);
        QCOMPARE(leaves, blocksPerPart.at(part));
    }
}

// [aich-615] "not available" (the file hash alone, one answer per request) for: a file we do not share, a file still
// downloading, a request with another root, a part past the end, a file held by a download, a file changed since it
// was hashed, a file whose AICH part hashes are not known; a request of a wrong size gets nothing (eMule drops the
// connection for it). Each is counted and logged.
void TstEd2kShare::aichRequestRefused()
{
    Node a;
    a.start();
    const QString path = makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 06.bin")), kPart + 4 * EMBLOCKSIZE, 61);
    const mx::SharedFile f = a.lib.addFile(path, true);
    const QString partPath = makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 07.bin")), kPart + 4 * EMBLOCKSIZE, 62);
    const mx::SharedFile partial = a.lib.addPartial(partPath, {{0, kPart}});
    const QString heldPath = makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 08.bin")), 2 * kPart, 63);
    const mx::SharedFile held = a.lib.addFile(heldPath, true);
    a.lib.setHeld(heldPath, true);
    const QString changedPath = makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 09.bin")), 2 * kPart, 64);
    const mx::SharedFile changed = a.lib.addFile(changedPath, true);
    const QString noPartsPath = makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 10.bin")), 2 * kPart, 65);
    const mx::SharedFile noPartsFile = a.lib.addFile(noPartsPath, true);
    a.lib.addFileAs(noPartsPath, noPartsFile.hashes.ed2k, noPartsFile.hashes.aich, {});   // the same file, no AICH part hashes
    {
        QFile c(changedPath);
        QVERIFY(c.open(QIODevice::ReadWrite));
        QVERIFY(c.setFileTime(changed.mtime.addSecs(-3600), QFileDevice::FileModificationTime));
    }
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    RawPeer r('\x77');
    QVERIFY(r.open(a.core()->tcpPort()));
    const QByteArray unknown = QByteArray::fromHex("0badf00d0badf00d0badf00d0badf00d");
    struct Ask { QByteArray hash; int part; QByteArray root; const char *log; };
    const QList<Ask> asks = {{unknown, 0, f.hashes.aich, "not shared"},
                             {partial.hashes.ed2k, 0, f.hashes.aich, "still downloading"},
                             {f.hashes.ed2k, 0, QByteArray(20, '\x5c'), "asked with another AICH root"},
                             {f.hashes.ed2k, 2, f.hashes.aich, "no such part"},
                             {held.hashes.ed2k, 1, held.hashes.aich, "held by a download"},
                             {changed.hashes.ed2k, 1, changed.hashes.aich, "the file changed"},
                             {noPartsFile.hashes.ed2k, 0, noPartsFile.hashes.aich, "AICH part hashes are not known"}};
    for (const Ask &q : asks) {
        r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(q.hash, q.part, q.root));
        const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
        QVERIFY2(p, q.log);
        QCOMPARE(p->payload, q.hash);
        QVERIFY2(a.logText().contains(QLatin1String(q.log)), qPrintable(QStringLiteral("%1\n%2").arg(QLatin1String(q.log), a.logText())));
    }
    r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, 0, f.hashes.aich) + QByteArray(1, '\0'));
    QTest::qWait(500);
    QVERIFY(!r.sawPacket(PROT_EMULE, OP_AICHANSWER));
    QCOMPARE(a.core()->trace().aichRefused, quint64(asks.size() + 1));
    QCOMPARE(a.core()->trace().aichAnswered, quint64(0));
    // the connection is still good: the same file asked right is answered
    r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, 1, f.hashes.aich));
    const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
    QVERIFY(p);
    QVERIFY(!readAichAnswer(p->payload).notAvailable);
}

// [aich-615] r2 the limits, keyed by the IP address (never the user hash, which a client chooses): one computation at
// a time per address (another client of the same address meanwhile: "not available", unless it asks for the part
// being read: it gets that answer, nothing more is read), kAichPerIp computations per address in 10 minutes and
// kAichPerMinute in all; beyond them "not available" at once and nothing read; what was computed is sent again without
// reading. The rows with other addresses need 127.0.0.2 ... (Linux).
void TstEd2kShare::aichRequestLimits()
{
    Node a;
    a.start();
    QList<mx::SharedFile> files;
    for (int i = 0; i < 4; ++i)
        files << a.lib.addFile(makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 1%1.bin").arg(i + 1)), 2 * kPart, 70 + i), true);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    a.lib.setReadDelayMs(30);   // a slow disk: a part takes about 0.3 s
    RawPeer pA('\x81'), pB('\x82');   // one address, two user hashes
    QVERIFY(pA.open(a.core()->tcpPort()));
    QVERIFY(pB.open(a.core()->tcpPort()));
    auto ask = [](RawPeer &p, const mx::SharedFile &f, int part) { p.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, part, f.hashes.aich)); };
    auto answered = [](const Pkt *p) { return p && !readAichAnswer(p->payload).notAvailable; };
    const qint64 before = a.lib.bytesRead();
    ask(pA, files[0], 0);
    QTest::qWait(60);
    ask(pB, files[0], 1);   // the same address while pA's part is read
    const Pkt *r = pB.waitPacket(PROT_EMULE, OP_AICHANSWER, 5000);
    QVERIFY(r);
    QCOMPARE(r->payload, files[0].hashes.ed2k);
    QVERIFY2(a.logText().contains(QStringLiteral("this address waits for another one")), qPrintable(a.logText()));
    ask(pB, files[0], 0);   // the part being read: pB waits for the same reading
    QVERIFY(answered(pA.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000)));
    QVERIFY(answered(pB.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000)));
    QCOMPARE(a.lib.bytesRead() - before, kPart);
    // two more for this address, then "not available" at once without reading, for either user hash
    for (int part : {0, 1}) {
        ask(pA, files[1], part);
        QVERIFY(answered(pA.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000)));
    }
    QCOMPARE(a.lib.bytesRead() - before, 3 * kPart);
    QElapsedTimer t;
    t.start();
    ask(pA, files[2], 0);
    r = pA.waitPacket(PROT_EMULE, OP_AICHANSWER, 5000);
    QVERIFY(r);
    QCOMPARE(r->payload, files[2].hashes.ed2k);
    QVERIFY2(t.elapsed() < 250, qPrintable(QString::number(t.elapsed())));   // nothing read: at once
    ask(pB, files[2], 0);
    r = pB.waitPacket(PROT_EMULE, OP_AICHANSWER, 5000);
    QVERIFY(r);
    QCOMPARE(r->payload, files[2].hashes.ed2k);
    QVERIFY2(a.logText().contains(QStringLiteral("this address asked for 3 parts in 10 minutes")), qPrintable(a.logText()));
    ask(pA, files[0], 0);   // computed before: sent again, nothing read
    QVERIFY(answered(pA.waitPacket(PROT_EMULE, OP_AICHANSWER, 5000)));
    QCOMPARE(a.lib.bytesRead() - before, 3 * kPart);
    QCOMPARE(a.core()->trace().aichAnswered, quint64(5));
    QCOMPARE(a.core()->trace().aichRefused, quint64(3));
    // other addresses: three more computations in this minute, then none for anybody
    if (!loopbackBindable(QStringLiteral("127.0.0.4"))) QSKIP("this system connects only from 127.0.0.1");
    RawPeer pC('\x83'), pD('\x84'), pE('\x85');
    pC.bindAddress = QStringLiteral("127.0.0.2");
    pD.bindAddress = QStringLiteral("127.0.0.3");
    pE.bindAddress = QStringLiteral("127.0.0.4");
    QVERIFY(pC.open(a.core()->tcpPort()));
    QVERIFY(pD.open(a.core()->tcpPort()));
    QVERIFY(pE.open(a.core()->tcpPort()));
    for (int part : {0, 1}) {
        ask(pC, files[2], part);
        QVERIFY(answered(pC.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000)));
    }
    ask(pD, files[0], 1);
    QVERIFY(answered(pD.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000)));
    QCOMPARE(a.lib.bytesRead() - before, 6 * kPart);
    ask(pE, files[3], 0);
    r = pE.waitPacket(PROT_EMULE, OP_AICHANSWER, 5000);
    QVERIFY(r);
    QCOMPARE(r->payload, files[3].hashes.ed2k);
    QVERIFY2(a.logText().contains(QStringLiteral("6 parts read for others in the last minute")), qPrintable(a.logText()));
    QCOMPARE(a.lib.bytesRead() - before, 6 * kPart);
}

// [aich-615] r2 the answers kept are at most kAichKept, and a full store loses its oldest answer only: the first of
// kAichKept + 1 answers is read again when asked, the second is sent without reading
void TstEd2kShare::aichAnswersKept()
{
    const auto limits = aichLimitsRaised();
    Node a;
    a.start();
    QList<mx::SharedFile> files;
    for (int i = 0; i <= UploadManager::kAichKept; ++i)
        files << a.lib.addFile(makeFile(a.dir.filePath(QStringLiteral("Sample Clip %1.bin").arg(i)), 2 * EMBLOCKSIZE + 1, 500 + i), true);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    RawPeer r('\x87');
    QVERIFY(r.open(a.core()->tcpPort()));
    auto askOk = [&](const mx::SharedFile &f) {
        r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, 0, f.hashes.aich));
        const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
        return p && !readAichAnswer(p->payload).notAvailable;
    };
    for (const mx::SharedFile &f : files) QVERIFY(askOk(f));
    qint64 read = a.lib.bytesRead();
    QVERIFY(askOk(files[1]));   // still kept
    QCOMPARE(a.lib.bytesRead(), read);
    QVERIFY(askOk(files[0]));   // the oldest, dropped: read again
    QCOMPARE(a.lib.bytesRead(), read + files[0].size);
    read = a.lib.bytesRead();
    QVERIFY(askOk(files.last()));   // kept
    QCOMPARE(a.lib.bytesRead(), read);
}

// [aich-615] the part is read off the main thread: with a slow disk (the read of a part takes about a second) a timer
// of the main thread keeps firing while the answer is computed
void TstEd2kShare::aichReadOffMainThread()
{
    Node a;
    a.start();
    const mx::SharedFile f = a.lib.addFile(makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 14.bin")), 2 * kPart, 80), true);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    RawPeer r('\x85');
    QVERIFY(r.open(a.core()->tcpPort()));
    a.lib.setReadDelayMs(100);
    QElapsedTimer clock;
    qint64 last = 0, widest = 0;
    int ticks = 0;
    QTimer timer;
    timer.setInterval(20);
    QObject::connect(&timer, &QTimer::timeout, &timer, [&] {
        const qint64 now = clock.elapsed();
        widest = qMax(widest, now - last);
        last = now;
        ++ticks;
    });
    clock.start();
    timer.start();
    r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, 1, f.hashes.aich));
    const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 15000);
    const qint64 took = clock.elapsed();
    timer.stop();
    QVERIFY(p);
    QVERIFY(!readAichAnswer(p->payload).notAvailable);
    QVERIFY2(took >= 900, qPrintable(QString::number(took)));   // ten reads of 1 MiB, 100 ms each
    QVERIFY2(widest < 400, qPrintable(QStringLiteral("the main thread stood still for %1 ms").arg(widest)));
    QVERIFY(ticks >= int(took / 20) / 3);
}

// [aich-615] a running upload on the same connection goes on undisturbed: the client takes a whole part block by block
// and asks for that part's recovery data in the middle; every block arrives whole and right, and so does the answer
void TstEd2kShare::aichDuringUpload()
{
    Node a;
    a.start();
    const QString path = makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 15.bin")), kPart + 3 * EMBLOCKSIZE, 90);
    const mx::SharedFile f = a.lib.addFile(path, true);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    a.lib.setReadDelayMs(10);
    QFile in(path);
    QVERIFY(in.open(QIODevice::ReadOnly));
    const QByteArray content = in.read(kPart);
    RawPeer r('\x86');
    QVERIFY(r.open(a.core()->tcpPort()));
    Writer q;
    q.hash16(f.hashes.ed2k);
    r.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(r.waitPacket(PROT_EDONKEY, OP_ACCEPTUPLOADREQ, 5000));
    QByteArray got(kPart, '\0');
    qint64 have = 0, next = 0, asked = 0;
    bool aichAsked = false;
    const Pkt *answer = nullptr;
    Pkt answerCopy;
    QString fault;
    auto askMore = [&] {
        Writer w;
        w.hash16(f.hashes.ed2k);
        QList<qint64> s, e;
        while (s.size() < 3 && next < kPart) { s << next; e << qMin(kPart, next + EMBLOCKSIZE); next = e.last(); }
        for (int i = 0; i < 3; ++i) w.u32(i < s.size() ? quint32(s[i]) : 0u);
        for (int i = 0; i < 3; ++i) w.u32(i < e.size() ? quint32(e[i]) : 0u);
        if (!s.isEmpty()) r.send(PROT_EDONKEY, OP_REQUESTPARTS, w.data());
        asked = next;
    };
    askMore();
    const bool done = waitFor([&] {
        for (int i = 0; i < r.got.size() && fault.isEmpty();) {
            const Pkt p = r.got.at(i);
            if (p.proto == PROT_EMULE && p.opcode == OP_AICHANSWER) { answerCopy = r.got.takeAt(i); answer = &answerCopy; continue; }
            if (!(p.proto == PROT_EDONKEY && p.opcode == OP_SENDINGPART)) { ++i; continue; }
            r.got.removeAt(i);
            Reader d(p.payload);
            if (d.hash16() != f.hashes.ed2k) { fault = QStringLiteral("wrong file"); break; }
            const qint64 s = d.u32(), e = d.u32();
            const QByteArray data = p.payload.mid(24);
            if (data.size() != e - s || e > kPart) { fault = QStringLiteral("bad data packet"); break; }
            got.replace(s, data.size(), data);
            have += data.size();
            if (!aichAsked && have >= EMBLOCKSIZE) {   // in the middle of the part
                aichAsked = true;
                r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, 0, f.hashes.aich));
            }
            if (have >= asked - EMBLOCKSIZE) askMore();
        }
        return !fault.isEmpty() || (have >= kPart && answer);
    }, 30000);
    QVERIFY2(done && fault.isEmpty(), qPrintable(QStringLiteral("%1, %2 of %3 bytes, answer %4\n%5").arg(fault).arg(have).arg(kPart).arg(answer != nullptr).arg(a.logText())));
    QCOMPARE(have, kPart);
    QVERIFY(got == content);
    const AichAnswer x = readAichAnswer(answer->payload);
    QVERIFY(x.ok && !x.notAvailable);
    QList<QByteArray> leaves;
    QCOMPARE(aichcheck::rootFrom(f.size, 0, x.hashes, &leaves), f.hashes.aich);
    QCOMPARE(leaves, fileBlocks(path, 0));
    QVERIFY(!r.sawPacket(PROT_EDONKEY, OP_OUTOFPARTREQS));
    QVERIFY(r.sock.state() == QAbstractSocket::ConnectedState);
}

// [aich-615] eMule's rule for an AICH root from sources: 10 networks of /20 that agree and 92 percent of all, a network
// counted once, a network that sent one root cannot bring another, the root a download came with wins (a source that
// differs is logged once), and the votes kept are bounded
void TstEd2kShare::aichTrustRule()
{
    Node a;
    a.start();
    Ed2kCore *core = a.core();
    QSignalSpy learned(core, &Ed2kCore::hashesLearned);
    const QByteArray rootA(20, '\xa1'), rootB(20, '\xb2'), rootL(20, '\x3c');
    int n = 0;
    auto download = [&](const QByteArray &aich) {
        mx::FileHashes h;
        h.ed2k = QByteArray(16, char(0x40 + ++n));
        h.aich = aich;
        DownloadCtx *d = core->ensureDownload(QStringLiteral("aich%1").arg(n), h, 3 * kPart, QStringLiteral("Sample Show - Episode %1.bin").arg(n));
        return std::make_pair(h.ed2k, d);
    };
    {   // 9 networks no, 10 yes
        auto [fh, d] = download({});
        QVERIFY(!d->aichKnown);
        for (int k = 0; k < 9; ++k) core->learnAich(fh, rootA, benchIp(k));
        QVERIFY(!d->aichKnown);
        QCOMPARE(learned.count(), 0);
        core->learnAich(fh, rootA, benchIp(9));
        QVERIFY(d->aichKnown);
        QCOMPARE(d->hashes.aich, rootA);
        QCOMPARE(learned.count(), 1);
        QCOMPARE(learned.takeFirst().at(1).value<mx::FileHashes>().aich, rootA);
        QVERIFY(d->aichVotes.isEmpty());   // dropped once trusted
    }
    {   // 10 of 11 (90.9 percent) no, 11 of 12 (91.7) no, 12 of 13 (92.3) yes
        auto [fh, d] = download({});
        core->learnAich(fh, rootB, benchIp(0));
        for (int k = 1; k <= 10; ++k) core->learnAich(fh, rootA, benchIp(k));
        QVERIFY(!d->aichKnown);
        core->learnAich(fh, rootA, benchIp(11));
        QVERIFY(!d->aichKnown);
        core->learnAich(fh, rootA, benchIp(12));
        QVERIFY(d->aichKnown);
        QCOMPARE(d->hashes.aich, rootA);
        QCOMPARE(learned.count(), 1);
        learned.clear();
    }
    {   // twelve addresses of one /20 are one network; a network that sent rootA cannot bring rootB
        auto [fh, d] = download({});
        for (int host = 0; host < 12; ++host) core->learnAich(fh, rootA, benchIp(0, host * 300));   // 198.18.0.x to 198.18.14.x
        core->learnAich(fh, rootB, benchIp(0, 7));
        QCOMPARE(d->aichVotes.size(), 1);
        QCOMPARE(d->aichVotes.value(rootA).size(), 1);
        for (int k = 1; k < 9; ++k) core->learnAich(fh, rootA, benchIp(k));
        QVERIFY(!d->aichKnown);   // 9 networks
        core->learnAich(fh, rootA, benchIp(9));
        QVERIFY(d->aichKnown);
        learned.clear();
    }
    {   // the root of the link is trusted at once and stays; the source that differs is logged once
        auto [fh, d] = download(rootL);
        QVERIFY(d->aichKnown);
        QCOMPARE(d->hashes.aich, rootL);
        for (int k = 0; k < 15; ++k) core->learnAich(fh, rootB, benchIp(k));
        QCOMPARE(d->hashes.aich, rootL);
        QCOMPARE(learned.count(), 0);
        QCOMPARE(a.logText().count(QStringLiteral("a source sent another one than the download has")), 1);
    }
    {   // a root the sources agreed on gives way to the one the download comes with later (the user adds the link)
        auto [fh, d] = download({});
        for (int k = 0; k < 10; ++k) core->learnAich(fh, rootB, benchIp(k));
        QVERIFY(d->aichKnown);
        learned.clear();
        mx::FileHashes h;
        h.ed2k = fh;
        h.aich = rootL;
        core->ensureDownload(d->id, h, 3 * kPart, QString());
        QCOMPARE(d->hashes.aich, rootL);
        QCOMPARE(d->ownAich, rootL);
        QCOMPARE(a.logText().count(QStringLiteral("the sources agreed on another one than the download has")), 1);
    }
    {   // bounded: at most kAichMaxRoots roots and kAichMaxVotes networks (private addresses, one /20 each)
        auto [fh, d] = download({});
        auto net = [](int k) { return ipFromString(QStringLiteral("10.%1.%2.1").arg(k / 16).arg((k % 16) * 16)); };
        auto root = [](int k) { return QCryptographicHash::hash(QByteArray::number(k), QCryptographicHash::Sha1); };
        for (int k = 0; k < 40; ++k) core->learnAich(fh, root(k), net(k));
        QCOMPARE(d->aichVotes.size(), Ed2kCore::kAichMaxRoots);
        QVERIFY(!d->aichVotes.contains(root(16)));
        for (int k = 40; k < 1400; ++k) core->learnAich(fh, root(k % 2), net(k));   // two kept roots, half each: never 92 percent
        qsizetype votes = 0;
        for (const QSet<quint32> &s : std::as_const(d->aichVotes)) votes += s.size();
        QCOMPARE(votes, qsizetype(Ed2kCore::kAichMaxVotes));
        QVERIFY(d->aichVotes.size() <= Ed2kCore::kAichMaxRoots);
        QVERIFY(!d->aichKnown);
    }
}

// [aich-615] a file whose root nobody sends and that came without one: nothing learnt, and our source asks an AICH
// client for the root in its file request (as before); [aich-616] a download that came with a root asks too. [kad-616] r5 the
// two sources share one connection (one file at a time): the client has neither file, which hands it to the other
void TstEd2kShare::aichNobodyVotes()
{
    QTcpServer up;
    QVERIFY(up.listen(QHostAddress::LocalHost));
    RawPeer peer('\x62');
    peer.listenPort = up.serverPort();
    peer.aichVersion = 1;
    QHash<QByteArray, bool> askedAich;   // file hash -> its file request had OP_AICHFILEHASHREQ
    std::vector<std::unique_ptr<QTcpSocket>> conns;
    std::vector<std::unique_ptr<RawPeer>> readers;
    QObject::connect(&up, &QTcpServer::newConnection, &up, [&] {
        while (QTcpSocket *raw = up.nextPendingConnection()) {
            conns.emplace_back(raw);
            readers.push_back(std::make_unique<RawPeer>('\x62'));
            RawPeer *rp = readers.back().get();
            auto read = [&, raw, rp] {
                rp->take(raw);
                while (!rp->got.isEmpty()) {
                    const Pkt p = rp->got.takeFirst();
                    if (p.proto == PROT_EDONKEY && p.opcode == OP_HELLO) RawPeer::sendOn(raw, PROT_EDONKEY, OP_HELLOANSWER, peer.helloBody(false));
                    if (p.proto == PROT_EMULE && (p.opcode == OP_MULTIPACKET || p.opcode == OP_MULTIPACKET_EXT)) {
                        Reader r(p.payload);
                        const QByteArray h = r.hash16();
                        r.skip(p.opcode == OP_MULTIPACKET_EXT ? 8 : 0);
                        bool aich = false;
                        while (r.ok() && r.remaining() > 0) {
                            const quint8 op = r.u8();
                            if (op == OP_REQUESTFILENAME) r.skip((r.u16() + 7) / 8 + 2);
                            else if (op == OP_REQUESTSOURCES2) r.skip(3);
                            else if (op == OP_AICHFILEHASHREQ) aich = true;
                        }
                        askedAich.insert(h, aich);
                        RawPeer::sendOn(raw, PROT_EDONKEY, OP_FILEREQANSNOFIL, h);   // r5 the other file's turn
                    }
                }
            };
            QObject::connect(raw, &QTcpSocket::readyRead, rp, read);
            read();
        }
    });
    Node b;
    b.start();
    QSignalSpy learned(b.core(), &Ed2kCore::hashesLearned);
    std::vector<std::unique_ptr<mx::RangeSource>> sources;
    QList<QByteArray> hashes;
    for (int k = 0; k < 2; ++k) {
        mx::FileHashes h;
        h.ed2k = QByteArray(16, char(0x50 + k));
        if (k == 1) h.aich = QByteArray(20, '\x3d');
        hashes << h.ed2k;
        mx::SearchSource src;
        src.net = mx::Net::ED2K;
        src.user.address = QStringLiteral("127.0.0.1:%1").arg(up.serverPort());
        const QString id = QStringLiteral("nv%1").arg(k);
        DownloadCtx *d = b.core()->ensureDownload(id, h, 3000000, QStringLiteral("Sample Show - Episode 2%1.bin").arg(k));
        QCOMPARE(d->aichKnown, k == 1);
        sources.emplace_back(b.plugin.openSource(id, h, 3000000, src));
        QVERIFY(sources.back());
        sources.back()->open();
    }
    QVERIFY2(waitFor([&] { return askedAich.size() >= 2; }, 15000), qPrintable(b.logText()));
    QCOMPARE(askedAich.value(hashes[0]), true);
    // [aich-616] a download that trusts a root asks too (eMule DownloadClient.cpp:386-391 always does): only a source
    // that said the same root is asked for recovery data
    QCOMPARE(askedAich.value(hashes[1]), true);
    DownloadCtx *d = b.core()->download(QStringLiteral("nv0"));
    QVERIFY(d && !d->aichKnown && d->hashes.aich.isEmpty());
    b.core()->learnAich(hashes[0], QByteArray(20, '\x3e'), benchIp(0));
    b.core()->learnAich(hashes[0], QByteArray(20, '\x3e'), benchIp(1));   // the old rule trusted two: not any more
    QVERIFY(!d->aichKnown);
    QCOMPARE(learned.count(), 0);
    sources.clear();
}

// ============================================================================ [rev-aich-615] reviewer's rows
namespace {
// A sparse file whose blocks are told apart by an 8-byte mark at their start (the rest is zeros): the first block of
// every part is marked, and every block of the parts in `full`. Its block hashes are computed in memory.
struct RevMarked {
    qint64 size = 0;
    quint32 seed = 0;
    QSet<qint64> full;
    QHash<qint64, QByteArray> zeroHash;   // by length
    qint64 partCount() const { return (size + kPart - 1) / kPart; }
    qint64 blockLen(qint64 p, qint64 b) const { return qMin<qint64>(EMBLOCKSIZE, qMin(kPart, size - p * kPart) - b * EMBLOCKSIZE); }
    bool marked(qint64 p, qint64 b) const { return b == 0 || full.contains(p); }
    QByteArray mark(qint64 p, qint64 b) const
    {
        QByteArray m(8, '\0');
        qToLittleEndian<quint32>(seed, m.data());
        qToLittleEndian<quint16>(quint16(p), m.data() + 4);
        qToLittleEndian<quint16>(quint16(b + 1), m.data() + 6);
        return m;
    }
    QByteArray blockHash(qint64 p, qint64 b)
    {
        const qint64 len = blockLen(p, b);
        if (!marked(p, b)) {
            auto it = zeroHash.find(len);
            if (it == zeroHash.end()) it = zeroHash.insert(len, QCryptographicHash::hash(QByteArray(len, '\0'), QCryptographicHash::Sha1));
            return *it;
        }
        QByteArray d(len, '\0');
        const QByteArray m = mark(p, b);
        memcpy(d.data(), m.constData(), size_t(qMin<qint64>(8, len)));
        return QCryptographicHash::hash(d, QCryptographicHash::Sha1);
    }
    QList<QByteArray> partBlocks(qint64 p)
    {
        QList<QByteArray> out;
        for (qint64 b = 0; b * EMBLOCKSIZE < qMin(kPart, size - p * kPart); ++b) out << blockHash(p, b);
        return out;
    }
    bool write(const QString &path) const
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly) || !f.resize(size)) return false;
        for (qint64 p = 0; p < partCount(); ++p)
            for (qint64 b = 0; b * EMBLOCKSIZE < qMin(kPart, size - p * kPart); ++b) {
                if (!marked(p, b)) continue;
                const qint64 len = qMin<qint64>(8, blockLen(p, b));
                if (!f.seek(p * kPart + b * EMBLOCKSIZE) || f.write(mark(p, b).left(len)) != len) return false;
            }
        return true;
    }
};

// what eMule 0.50a's ProcessAICHRequest would send for (hash, part) of a file whose complete tree is `ref`
QByteArray revEmuleAnswer(emuleref::HashSet &ref, const QByteArray &ed2k, qint64 size, qint64 part, bool *answers)
{
    const qint64 partCount = (size + kPart - 1) / kPart;
    *answers = size > EMBLOCKSIZE && part < partCount && size - kPart * part > EMBLOCKSIZE;
    if (!*answers) return ed2k;
    emuleref::MemFile out;
    out.d = ed2k;
    out.writeU16(quint16(part));
    out.writeHash(ref.tree.m_Hash);
    if (!ref.CreatePartRecoveryData(quint64(part) * kPart, &out)) return QByteArray("emule writer failed");
    return out.d;
}

QString revFirstDiff(const QByteArray &a, const QByteArray &b)
{
    qsizetype i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) ++i;
    return QStringLiteral("sizes %1/%2, first difference at byte %3").arg(a.size()).arg(b.size()).arg(i);
}
} // namespace

// [rev-aich-615] OctoMX's OP_AICHANSWER compared byte for byte with what a port of eMule 0.50a's writer
// (CreatePartRecoveryData over the complete tree) sends, and read by a port of eMule's reader (ProcessAICHAnswer,
// ReadRecoveryData, SetHash, VerifyHashTree). Refusals must be where eMule refuses.
void TstEd2kShare::revAichWireEmule()
{
    const auto limits = aichLimitsRaised();   // [aich-615] r2 one address asks for many parts
    Node a;
    a.start();
    RawPeer r('\x91');
    r.aichVersion = 1;
    QVERIFY(r.open(a.core()->tcpPort()));
    struct Case { qint64 size; QList<int> parts; };   // parts empty: every part and one past the end
    const qint64 oldMax = 441 * kPart;
    const QList<Case> cases = {
        {EMBLOCKSIZE, {}}, {EMBLOCKSIZE + 1, {}}, {3 * EMBLOCKSIZE + 5, {}}, {kPart - 1, {}}, {kPart, {}}, {kPart + 1, {}},
        {kPart + EMBLOCKSIZE, {}}, {kPart + EMBLOCKSIZE + 1, {}}, {2 * kPart, {}}, {2 * kPart + 100, {}}, {3 * kPart - 1000, {}},
        {4 * kPart, {}}, {5 * kPart, {}}, {6 * kPart + 777, {}}, {7 * kPart + 3 * EMBLOCKSIZE, {}}, {9 * kPart - 1, {}},
        {9 * kPart, {}}, {13 * kPart + 5 * EMBLOCKSIZE + 3, {}}, {3 * kPart + 7, {0, 0xFFFF}},
        {oldMax, {0, 1, 127, 128, 219, 220, 255, 256, 383, 439, 440, 441}},
        {oldMax + 1, {0, 220, 440, 441}},
        {oldMax + EMBLOCKSIZE + 1, {0, 255, 440, 441}},
        {442 * kPart + kPart / 2, {0, 1, 300, 440, 441, 442, 443}},
    };
    int answered = 0, refused = 0;
    for (int ci = 0; ci < cases.size(); ++ci) {
        const qint64 size = cases[ci].size;
        RevMarked m;
        m.size = size;
        m.seed = quint32(7000 + ci);
        QList<int> parts = cases[ci].parts;
        if (parts.isEmpty()) for (int p = 0; p <= m.partCount(); ++p) parts << p;
        for (int p : parts) if (p < m.partCount()) m.full.insert(p);
        const QString path = a.dir.filePath(QStringLiteral("Rev Sample %1.bin").arg(ci));
        QVERIFY(m.write(path));
        emuleref::HashSet ref{quint64(size)};
        QVERIFY(ref.build([&](quint64 p, quint64 b) { return m.blockHash(qint64(p), qint64(b)); }));
        const QByteArray root = ref.tree.m_Hash;
        QList<QByteArray> partHashes;
        for (qint64 p = 0; p < m.partCount(); ++p) partHashes << ref.partHash(quint64(p));
        // the library's AICH (AichHasher) of the same blocks must give the same root and part hashes
        QList<QList<QByteArray>> bpp;
        for (qint64 p = 0; p < m.partCount(); ++p) bpp << m.partBlocks(p);
        QList<QByteArray> mxParts;
        QCOMPARE(mx::hash::AichHasher::rootFromBlocks(bpp, size, &mxParts), root);
        QCOMPARE(mxParts, partHashes);
        const QByteArray ed2k = QCryptographicHash::hash(QByteArray("rev sample ") + QByteArray::number(ci), QCryptographicHash::Md4);
        a.lib.addFileAs(path, ed2k, root, partHashes);
        for (int part : parts) {
            r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(ed2k, part, root));
            const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 30000);
            QVERIFY2(p, qPrintable(QStringLiteral("size %1 part %2 no answer\n%3").arg(size).arg(part).arg(a.logText())));
            bool emuleAnswers = false;
            const QByteArray expected = revEmuleAnswer(ref, ed2k, size, part, &emuleAnswers);
            QVERIFY2(p->payload == expected,
                     qPrintable(QStringLiteral("size %1 part %2 (eMule %3): %4").arg(size).arg(part)
                                    .arg(emuleAnswers ? "answers" : "refuses", revFirstDiff(p->payload, expected))));
            if (emuleAnswers) {
                QString why;
                QList<QByteArray> leaves;
                QVERIFY2(emuleref::processAichAnswer(p->payload, ed2k, quint16(part), root, quint64(size), &why, &leaves),
                         qPrintable(QStringLiteral("size %1 part %2: eMule's reader refuses: %3").arg(size).arg(part).arg(why)));
                QCOMPARE(leaves, m.partBlocks(part));
                // negative controls: the reader port must refuse a flipped hash byte and two entries swapped
                QByteArray bad = p->payload;
                bad[bad.size() - 3] = char(bad[bad.size() - 3] ^ 1);
                QVERIFY(!emuleref::processAichAnswer(bad, ed2k, quint16(part), root, quint64(size), &why));
                const int idw = size > qint64(emuleref::OLD_MAX_EMULE_FILE_SIZE) ? 4 : 2, head = 16 + 2 + 20 + (idw == 4 ? 4 : 2);
                const int ent = idw + 20;
                if (p->payload.size() >= head + 2 * ent) {
                    QByteArray sw = p->payload;
                    const QByteArray e0 = sw.mid(head, ent), e1 = sw.mid(head + ent, ent);
                    if (e0.mid(idw) != e1.mid(idw)) {
                        sw.replace(head, ent, e0.left(idw) + e1.mid(idw));
                        sw.replace(head + ent, ent, e1.left(idw) + e0.mid(idw));
                        QVERIFY(!emuleref::processAichAnswer(sw, ed2k, quint16(part), root, quint64(size), &why));
                    }
                }
                ++answered;
            } else {
                ++refused;
            }
        }
        QFile::remove(path);
    }
    qInfo("rev: %d answers equal to eMule's and accepted by its reader, %d refusals where eMule refuses", answered, refused);
}

// [rev-aich-615] files of random bytes hashed by the test library with AichHasher (the path a real share takes):
// every part's answer equals eMule's writer over a tree built from the bytes on disk
void TstEd2kShare::revAichRandomFiles()
{
    const auto limits = aichLimitsRaised();   // [aich-615] r2 one address asks for many parts
    Node a;
    a.start();
    RawPeer r('\x92');
    QVERIFY(r.open(a.core()->tcpPort()));
    const QList<qint64> sizes = {2 * EMBLOCKSIZE + 3, kPart + EMBLOCKSIZE + 1, 3 * kPart - 5, 6 * kPart + 12345};
    for (int i = 0; i < sizes.size(); ++i) {
        const qint64 size = sizes[i];
        const QString path = makeFile(a.dir.filePath(QStringLiteral("Rev Random %1.bin").arg(i)), size, 9100 + i);
        const mx::SharedFile f = a.lib.addFile(path, true);
        QCOMPARE(f.hashes.aich.size(), 20);
        const qint64 parts = (size + kPart - 1) / kPart;
        QList<QList<QByteArray>> blocks;
        for (qint64 p = 0; p < parts; ++p) blocks << fileBlocks(path, p);
        emuleref::HashSet ref{quint64(size)};
        QVERIFY(ref.build([&](quint64 p, quint64 b) { return blocks.at(qsizetype(p)).at(qsizetype(b)); }));
        QCOMPARE(f.hashes.aich, ref.tree.m_Hash);
        for (int part = 0; part <= parts; ++part) {
            r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, part, f.hashes.aich));
            const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 30000);
            QVERIFY(p);
            bool answers = false;
            const QByteArray expected = revEmuleAnswer(ref, f.hashes.ed2k, size, part, &answers);
            QVERIFY2(p->payload == expected, qPrintable(QStringLiteral("size %1 part %2: %3").arg(size).arg(part).arg(revFirstDiff(p->payload, expected))));
            if (answers) {
                QString why;
                QVERIFY2(emuleref::processAichAnswer(p->payload, f.hashes.ed2k, quint16(part), f.hashes.aich, quint64(size), &why), qPrintable(why));
            }
        }
    }
}

// [rev-aich-615] how much reading one client and two clients cause by asking for one part after the other (no
// repetition, so nothing comes from the kept answers), and how long the main thread stands still meanwhile.
// [aich-615] r2 fixed (it measured 40 GB a minute for one client): one address gets kAichPerIp parts read in 10
// minutes, everybody together kAichPerMinute in a minute; the rest is "not available" at once. The two clients of the
// second round connect from 127.0.0.2 and 127.0.0.3 where the system allows it (else from 127.0.0.1 too).
void TstEd2kShare::revAichDiskRate()
{
    Node a;
    a.start();
    RevMarked m;
    m.size = 440 * kPart;
    m.seed = 77;
    const QString path = a.dir.filePath(QStringLiteral("Rev Rate.bin"));
    QVERIFY(m.write(path));
    QList<QList<QByteArray>> bpp;
    for (qint64 p = 0; p < m.partCount(); ++p) bpp << m.partBlocks(p);
    QList<QByteArray> parts;
    const QByteArray root = mx::hash::AichHasher::rootFromBlocks(bpp, m.size, &parts);
    const QByteArray ed2k = QByteArray::fromHex("5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a");
    a.lib.addFileAs(path, ed2k, root, parts);
    std::vector<std::unique_ptr<RawPeer>> peers;
    const bool others = loopbackBindable(QStringLiteral("127.0.0.3"));
    for (char c : {'\xa1', '\xa2', '\xa3'}) {
        peers.push_back(std::make_unique<RawPeer>(c));
        if (others && c != '\xa1') peers.back()->bindAddress = QStringLiteral("127.0.0.%1").arg(int(c) - int(char(0xa0)) + 1);
        QVERIFY(peers.back()->open(a.core()->tcpPort()));
    }
    qint64 roundBytes[2] = {0, 0};
    QElapsedTimer gapClock;
    qint64 last = 0, widest = 0;
    QTimer timer;
    timer.setInterval(10);
    QObject::connect(&timer, &QTimer::timeout, &timer, [&] { const qint64 n = gapClock.elapsed(); widest = qMax(widest, n - last); last = n; });
    for (int clients : {1, 2}) {
        const qint64 before = a.lib.bytesRead();
        const quint64 answeredBefore = a.core()->trace().aichAnswered;
        const size_t first = clients == 1 ? 0 : 1;   // round 2: the clients of the other addresses
        int next = clients == 1 ? 0 : 200;
        QElapsedTimer t;
        t.start();
        gapClock.start();
        last = 0;
        widest = 0;
        timer.start();
        QList<int> pending;
        for (int c = 0; c < clients; ++c) { peers[first + size_t(c)]->send(PROT_EMULE, OP_AICHREQUEST, aichRequest(ed2k, next++, root)); }
        while (t.elapsed() < 4000) {
            QTest::qWait(1);
            for (int c = 0; c < clients; ++c) {
                RawPeer &p = *peers[first + size_t(c)];
                bool got = false;
                for (int i = 0; i < p.got.size() && !got; ++i)
                    if (p.got[i].opcode == OP_AICHANSWER) { p.got.removeAt(i); got = true; }
                if (got) p.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(ed2k, next++ % 440, root));
            }
        }
        timer.stop();
        const double s = t.elapsed() / 1000.0;
        const double mb = double(a.lib.bytesRead() - before) / 1e6;
        qInfo("rev: %d client(s): %.0f MB read in %.1f s = %.0f MB/s = %.1f GB/min, %llu answers, widest main-thread gap %lld ms",
              clients, mb, s, mb / s, mb / s * 60 / 1000, (unsigned long long)(a.core()->trace().aichAnswered - answeredBefore), widest);
        QTest::qWait(1500);   // the last computations end
        roundBytes[clients - 1] = a.lib.bytesRead() - before;
        for (auto &p : peers) p->got.clear();
    }
    qInfo("rev: r2 limits: round 1 read %lld parts, round 2 %lld parts (%s), %llu refused", (long long)(roundBytes[0] / kPart),
          (long long)(roundBytes[1] / kPart), others ? "two other addresses" : "the same address",
          (unsigned long long)a.core()->trace().aichRefused);
    QCOMPARE(roundBytes[0], UploadManager::kAichPerIp * kPart);   // one address: kAichPerIp parts, then nothing
    QCOMPARE(roundBytes[1], others ? (UploadManager::kAichPerMinute - UploadManager::kAichPerIp) * kPart : 0);
    QVERIFY(widest < 500);
}

// [rev-aich-615] a request, then the connection dropped at once while the part is read, many times over (with
// distinct and with the same user hash); afterwards a new client is answered and nothing is left waiting
void TstEd2kShare::revAichDisconnectStorm()
{
    const auto limits = aichLimitsRaised();   // [aich-615] r2 one address asks for many parts
    Node a;
    a.start();
    RevMarked m;
    m.size = 300 * kPart;
    m.seed = 78;
    const QString path = a.dir.filePath(QStringLiteral("Rev Storm.bin"));
    QVERIFY(m.write(path));
    QList<QList<QByteArray>> bpp;
    for (qint64 p = 0; p < m.partCount(); ++p) bpp << m.partBlocks(p);
    QList<QByteArray> parts;
    const QByteArray root = mx::hash::AichHasher::rootFromBlocks(bpp, m.size, &parts);
    const QByteArray ed2k = QByteArray::fromHex("5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b5b");
    a.lib.addFileAs(path, ed2k, root, parts);
    a.lib.setReadDelayMs(3);
    for (int i = 0; i < 250; ++i) {
        RawPeer p(char(i % 2 ? 0x10 + (i % 200) : 0x7e));
        if (!p.open(a.core()->tcpPort())) continue;
        p.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(ed2k, i % 300, root));
        if (i % 3 == 0) QTest::qWait(5);
        p.sock.abort();
    }
    QTest::qWait(1500);
    RawPeer last('\x7d');
    QVERIFY(last.open(a.core()->tcpPort()));
    last.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(ed2k, 299, root));
    const Pkt *ans = last.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
    QVERIFY(ans);
    QVERIFY2(!readAichAnswer(ans->payload).notAvailable, qPrintable(a.logText().right(2000)));
    RawPeer same('\x7e');   // the user hash used by the dropped clients
    QVERIFY(same.open(a.core()->tcpPort()));
    same.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(ed2k, 298, root));
    ans = same.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
    QVERIFY(ans);
    QVERIFY2(!readAichAnswer(ans->payload).notAvailable, qPrintable(a.logText().right(2000)));
    qInfo("rev: storm: %llu answered, %llu refused", (unsigned long long)a.core()->trace().aichAnswered,
          (unsigned long long)a.core()->trace().aichRefused);
}

// [rev-aich-615] the program quits while a part is read: the end waits for the worker, nothing crashes; how long.
// [aich-615] r2 fixed (it took 1.2 to 1.4 s): the reading stops within 1 MiB, the quit returns within 300 ms
void TstEd2kShare::revAichQuitWhileReading()
{
    for (int round = 0; round < 5; ++round) {
        auto a = std::make_unique<Node>();
        a->start();
        const mx::SharedFile f = a->lib.addFile(makeFile(a->dir.filePath(QStringLiteral("Rev Quit.bin")), 2 * kPart, 95 + round), true);
        a->lib.setReadDelayMs(150);   // about 1.5 s per part
        RawPeer r('\x93');
        QVERIFY(r.open(a->core()->tcpPort()));
        r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, 1, f.hashes.aich));
        RawPeer r2('\x94');
        QVERIFY(r2.open(a->core()->tcpPort()));
        r2.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, 0, f.hashes.aich));
        QTest::qWait(100 + 50 * round);
        QElapsedTimer t;
        t.start();
        a.reset();
        qInfo("rev: quit while reading took %lld ms", t.elapsed());
        QVERIFY2(t.elapsed() < 300, qPrintable(QString::number(t.elapsed())));
        QTest::qWait(50);
    }
}

// [rev-aich-615] the file's bytes change while its part is read, its size and modification time put back: the answer
// must not be sent from the new bytes (they do not lead to the root)
void TstEd2kShare::revAichContentSwap()
{
    Node a;
    a.start();
    const QString path = makeFile(a.dir.filePath(QStringLiteral("Rev Swap.bin")), 2 * kPart, 96);
    const mx::SharedFile f = a.lib.addFile(path, true);
    a.lib.setReadDelayMs(60);
    RawPeer r('\x95');
    QVERIFY(r.open(a.core()->tcpPort()));
    r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, 1, f.hashes.aich));
    QTest::qWait(150);
    {
        QFile c(path);
        QVERIFY(c.open(QIODevice::ReadWrite));
        QVERIFY(c.seek(kPart + 48 * EMBLOCKSIZE + 3));   // near the end of the part: read last
        QVERIFY(c.write(QByteArray(1000, '\x42')) == 1000);
        c.close();
        QFile t(path);
        QVERIFY(t.open(QIODevice::ReadWrite));
        QVERIFY(t.setFileTime(f.mtime, QFileDevice::FileModificationTime));
    }
    const Pkt *p = r.waitPacket(PROT_EMULE, OP_AICHANSWER, 15000);
    QVERIFY(p);
    QCOMPARE(p->payload, f.hashes.ed2k);
    QVERIFY2(a.logText().contains(QStringLiteral("do not lead to the AICH root")), qPrintable(a.logText()));
}

// [rev-aich-615] the /20 of eMule (ip & 0x00F0FFFF in eD2k order) with addresses that differ in one octet only; the
// root once trusted and later contradicted by many networks (eMule keeps counting after AICH_TRUSTED and moves to
// the new majority); the cost of 100,000 votes over 200 downloads
void TstEd2kShare::revAichTrustBytes()
{
    Node a;
    a.start();
    Ed2kCore *core = a.core();
    int n = 0;
    auto download = [&] {
        mx::FileHashes h;
        h.ed2k = QCryptographicHash::hash(QByteArray::number(++n), QCryptographicHash::Md4);
        core->ensureDownload(QStringLiteral("rev%1").arg(n), h, 3 * kPart, QStringLiteral("Rev %1.bin").arg(n));
        return std::make_pair(h.ed2k, core->download(QStringLiteral("rev%1").arg(n)));
    };
    const QByteArray A(20, '\x01'), B(20, '\x02');
    auto votesFor = [&](const QStringList &ips) {
        auto [fh, d] = download();
        for (const QString &ip : ips) core->learnAich(fh, A, ipFromString(ip));
        return d->aichVotes.value(A).size();
    };
    QStringList o4, o3low, o3high, o2, o1;
    for (int i = 0; i < 9; ++i) {
        o4 << QStringLiteral("203.0.113.%1").arg(1 + i * 20);
        o3low << QStringLiteral("203.0.%1.9").arg(112 + i % 16);
        o3high << QStringLiteral("203.0.%1.9").arg(i * 16);
        o2 << QStringLiteral("203.%1.113.9").arg(i * 20);
        o1 << QStringLiteral("%1.0.113.9").arg(100 + i);
    }
    const qsizetype v4 = votesFor(o4), v3l = votesFor(o3low), v3h = votesFor(o3high), v2 = votesFor(o2), v1 = votesFor(o1);
    qInfo("rev: networks counted out of 9 addresses differing in octet 4: %lld, octet 3 low nibble: %lld, octet 3 high nibble: %lld, octet 2: %lld, octet 1: %lld",
          (long long)v4, (long long)v3l, (long long)v3h, (long long)v2, (long long)v1);
    QCOMPARE(v4, 1);
    QCOMPARE(v3l, 1);
    QCOMPARE(v3h, 9);
    QCOMPARE(v2, 9);
    QCOMPARE(v1, 9);
    {   // trusted A, then 300 other networks send B: eMule would move to B (UntrustedHashReceived runs in AICH_TRUSTED)
        auto [fh, d] = download();
        for (int k = 0; k < 10; ++k) core->learnAich(fh, A, benchIp(k));
        QVERIFY(d->aichKnown);
        for (int k = 0; k < 300; ++k) core->learnAich(fh, B, ipFromString(QStringLiteral("100.%1.%2.1").arg(64 + k / 16).arg((k % 16) * 16)));
        qInfo("rev: after A trusted by 10 networks and B sent by 300 more: OctoMX keeps %s (eMule 0.50a would take B: 300 of 310 = 96 percent)",
              d->hashes.aich == A ? "A" : "B");
        // [aich-615] r2 kept as it is, documented where it differs from eMule (ed2k_core.cpp learnAich): no change once
        // trusted (the engine took the root as trusted then), nothing more counted
        QCOMPARE(d->hashes.aich, A);
        QVERIFY(d->aichVotes.isEmpty());
    }
    {   // cost and memory: 100,000 votes from distinct networks over 200 downloads
        QList<QByteArray> hashes;
        for (int i = 0; i < 200; ++i) hashes << download().first;
        QElapsedTimer t;
        t.start();
        for (int k = 0; k < 100000; ++k) {
            const quint32 ip = ipFromString(QStringLiteral("%1.%2.%3.1").arg(1 + k / 4096 % 200).arg(k / 16 % 256).arg((k % 16) * 16));
            core->learnAich(hashes[k % 200], QCryptographicHash::hash(QByteArray::number(k % 37), QCryptographicHash::Sha1), ip);
        }
        qsizetype maxVotes = 0, maxRoots = 0;
        for (int i = 0; i < 200; ++i) {
            DownloadCtx *d = core->download(QStringLiteral("rev%1").arg(n - 199 + i));
            qsizetype v = 0;
            for (const QSet<quint32> &s : std::as_const(d->aichVotes)) v += s.size();
            maxVotes = qMax(maxVotes, v);
            maxRoots = qMax(maxRoots, d->aichVotes.size());
        }
        qInfo("rev: 100,000 votes over 200 downloads in %lld ms; at most %lld votes and %lld roots kept per download", t.elapsed(),
              (long long)maxVotes, (long long)maxRoots);
        QVERIFY(maxVotes <= Ed2kCore::kAichMaxVotes);
        QVERIFY(maxRoots <= Ed2kCore::kAichMaxRoots);
    }
}

// [rev-aich-615] the engine hands its unconfirmed hints to findSources (Download::findSources merges m_hinted into
// the hashes it passes): a hint's AICH root becomes "the download's own" and the sources' agreement is never heard.
// [aich-615] r2 fixed in the engine: Download::findSources, openSource and networkCameUp drop an AICH root the download
// does not trust (tst_engine_sources aichHintNotHandedOn). What the core gets for a download with only a hint's root W
// is the file hash alone, so 30 networks that agree on R make R trusted, and it is handed to the engine.
void TstEd2kShare::revAichHintBlocksVotes()
{
    Node a;
    a.start();
    Ed2kCore *core = a.core();
    QSignalSpy learned(core, &Ed2kCore::hashesLearned);
    mx::FileHashes h;
    h.ed2k = QByteArray(16, '\x66');   // the hint's root W is not among them any more
    core->findSources(QStringLiteral("revhint"), h, 3 * kPart, QStringLiteral("Rev Hint.bin"));
    DownloadCtx *d = core->download(QStringLiteral("revhint"));
    QVERIFY(d);
    QVERIFY(!d->aichKnown);
    const QByteArray right(20, '\x0c');
    for (int k = 0; k < 30; ++k) core->learnAich(h.ed2k, right, benchIp(k));
    qInfo("rev: hint root W, 30 networks agree on R: aichKnown=%d, root kept=%s, hashesLearned emitted %lld times",
          int(d->aichKnown), d->hashes.aich == right ? "R" : "W", (long long)learned.count());
    QVERIFY(d->aichKnown);
    QCOMPARE(d->hashes.aich, right);
    QCOMPARE(learned.count(), 1);
    QCOMPARE(learned.first().at(1).value<mx::FileHashes>().aich, right);
}

// ============================================================================ [rev-aich-615] r2 reviewer's rows
namespace {
qint64 revRssKb()
{
    QFile f(QStringLiteral("/proc/self/status"));
    if (!f.open(QIODevice::ReadOnly)) return -1;
    for (const QByteArray &l : f.readAll().split('\n'))
        if (l.startsWith("VmRSS:")) return l.mid(6).trimmed().split(' ').first().toLongLong();
    return -1;
}
struct RevBigShare {
    QByteArray ed2k, root;
    qint64 size = 0;
};
RevBigShare revShare(Node &a, int parts, quint32 seed, const char *hex)
{
    RevMarked m;
    m.size = parts * kPart;
    m.seed = seed;
    RevBigShare s;
    const QString path = a.dir.filePath(QStringLiteral("Rev R2 %1.bin").arg(seed));
    if (!m.write(path)) return s;
    QList<QList<QByteArray>> bpp;
    for (qint64 p = 0; p < m.partCount(); ++p) bpp << m.partBlocks(p);
    QList<QByteArray> ph;
    s.root = mx::hash::AichHasher::rootFromBlocks(bpp, m.size, &ph);
    s.ed2k = QByteArray::fromHex(hex);
    s.size = m.size;
    a.lib.addFileAs(path, s.ed2k, s.root, ph);
    return s;
}
} // namespace

// [rev-aich-615] r2 twenty clients of one address, each its own user hash, ask for distinct parts at once and then
// again one after the other: one address gets kAichPerIp parts read in all
void TstEd2kShare::revR2ManyHashesOneIp()
{
    Node a;
    a.start();
    const RevBigShare s = revShare(a, 40, 201, "c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1c1");
    QVERIFY(!s.root.isEmpty());
    std::vector<std::unique_ptr<RawPeer>> peers;
    for (int i = 0; i < 20; ++i) {
        peers.push_back(std::make_unique<RawPeer>(char(0x20 + i)));
        QVERIFY(peers.back()->open(a.core()->tcpPort()));
    }
    const qint64 before = a.lib.bytesRead();
    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 20; ++i) peers[size_t(i)]->send(PROT_EMULE, OP_AICHREQUEST, aichRequest(s.ed2k, round * 20 + i, s.root));
        for (int i = 0; i < 20; ++i) QVERIFY(peers[size_t(i)]->waitPacket(PROT_EMULE, OP_AICHANSWER, 15000));
    }
    qInfo("rev r2: 20 user hashes of one address, 40 requests: %lld parts read", (long long)((a.lib.bytesRead() - before) / kPart));
    QVERIFY(a.lib.bytesRead() - before <= UploadManager::kAichPerIp * kPart);
}

// [rev-aich-615] r2 one connection repeats the request for a part that is being read (slow disk) many times: every
// repetition joined the waiting list (7 MB and 3,337 answers measured). [aich-615] r3: it waits once.
void TstEd2kShare::revR2WaiterPile()
{
    Node a;
    a.start();
    const RevBigShare s = revShare(a, 3, 202, "c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2c2");
    a.lib.setReadDelayMs(400);   // about 4 s for the part
    RawPeer first('\x31');
    QVERIFY(first.open(a.core()->tcpPort()));
    first.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(s.ed2k, 1, s.root));
    QTest::qWait(100);
    RawPeer spam('\x32');
    spam.sock.setReadBufferSize(4096);   // it hardly reads what it gets
    QVERIFY(spam.open(a.core()->tcpPort()));
    const qint64 rss0 = revRssKb();
    const QByteArray one = [&] {
        QByteArray d;
        const QByteArray body = aichRequest(s.ed2k, 1, s.root);
        d.append(char(PROT_EMULE));
        const quint32 len = quint32(body.size() + 1);
        for (int i = 0; i < 4; ++i) d.append(char((len >> (8 * i)) & 0xff));
        d.append(char(OP_AICHREQUEST)).append(body);
        return d;
    }();
    const int n = 200000;
    QByteArray burst;
    for (int i = 0; i < 1000; ++i) burst += one;
    for (int i = 0; i < n / 1000; ++i) {
        spam.sock.write(burst);
        QTest::qWait(1);
    }
    QTest::qWait(1500);
    const qint64 rss1 = revRssKb();
    const quint64 answered0 = a.core()->trace().aichAnswered;
    QVERIFY(first.waitPacket(PROT_EMULE, OP_AICHANSWER, 15000));
    QTest::qWait(500);
    const quint64 answered = a.core()->trace().aichAnswered - answered0;
    qInfo("rev r2: %d repeated requests on one connection while the part is read: RSS grew %lld KB while waiting; "
          "%llu answers then sent, spam connection %s",
          n, rss1 - rss0, (unsigned long long)answered, spam.sock.state() == QAbstractSocket::ConnectedState ? "still open" : "closed");
    // [aich-615] r3 a connection that already waits for that part is not added again: one answer each for the two
    QVERIFY2(answered <= 2, "repeated requests of one waiting connection were answered more than once");
}

// [rev-aich-615] r2 the client whose request started the reading goes away; the others waiting for that part are
// answered, and its address may ask again afterwards
void TstEd2kShare::revR2FirstWaiterGone()
{
    Node a;
    a.start();
    const RevBigShare s = revShare(a, 3, 203, "c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3c3");
    a.lib.setReadDelayMs(50);
    auto starter = std::make_unique<RawPeer>('\x41');
    QVERIFY(starter->open(a.core()->tcpPort()));
    starter->send(PROT_EMULE, OP_AICHREQUEST, aichRequest(s.ed2k, 0, s.root));
    QTest::qWait(100);
    RawPeer other('\x42');
    QVERIFY(other.open(a.core()->tcpPort()));
    other.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(s.ed2k, 0, s.root));
    QTest::qWait(50);
    starter->sock.abort();
    starter.reset();
    const Pkt *p = other.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
    QVERIFY(p);
    QVERIFY(!readAichAnswer(p->payload).notAvailable);
    other.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(s.ed2k, 1, s.root));
    p = other.waitPacket(PROT_EMULE, OP_AICHANSWER, 10000);
    QVERIFY(p);
    QVERIFY2(!readAichAnswer(p->payload).notAvailable, qPrintable(a.logText().right(1500)));
}

// [rev-aich-615] r2 the quit while one read call itself blocks (a hung share: the stop flag is only looked at between
// calls): how long the quit waits
void TstEd2kShare::revR2QuitBlockedRead()
{
    auto a = std::make_unique<Node>();
    a->start();
    const mx::SharedFile f = a->lib.addFile(makeFile(a->dir.filePath(QStringLiteral("Rev Hung.bin")), 2 * kPart, 204), true);
    a->lib.setReadDelayMs(4000);   // one read() call takes 4 s
    RawPeer r('\x51');
    QVERIFY(r.open(a->core()->tcpPort()));
    r.send(PROT_EMULE, OP_AICHREQUEST, aichRequest(f.hashes.ed2k, 1, f.hashes.aich));
    QTest::qWait(300);
    QElapsedTimer t;
    t.start();
    a.reset();
    qInfo("rev r2: quit with one read call blocked for 4 s took %lld ms", t.elapsed());
}

// [aich-616] the downloader asks: two OctoMX nodes on loopback. b downloads a's file (AICH hashed); once b's source heard
// a's root it can ask for the recovery data of a part, and what a answers is proven by the root and gives the part's
// blocks as they are in the file
void TstEd2kShare::aichRecoveryAskedOfOctoMx()
{
    Node a, b;
    a.start();
    b.start();
    QVERIFY(waitFor([&] { return a.core()->tcpPort() != 0 && b.core()->tcpPort() != 0; }, 5000));
    const qint64 size = 3 * kPart + 4321;
    const QString path = makeFile(a.dir.filePath(QStringLiteral("Sample Show - Episode 11.bin")), size, 616);
    const mx::SharedFile f = a.lib.addFile(path, true);
    QCOMPARE(f.hashes.aich.size(), 20);
    a.plugin.setSharedFiles(a.lib.sharedFiles());
    mx::SearchSource src;
    src.net = mx::Net::ED2K;
    src.user.address = QStringLiteral("127.0.0.1:%1").arg(a.core()->tcpPort());
    b.core()->ensureDownload(QStringLiteral("dl"), f.hashes, size, QStringLiteral("Sample Show - Episode 11.bin"));
    std::unique_ptr<mx::RangeSource> rs(b.plugin.openSource(QStringLiteral("dl"), f.hashes, size, src));
    QVERIFY(rs);
    QSignalSpy got(rs.get(), &mx::RangeSource::hashSetReceived);
    rs->open();
    QVERIFY2(waitFor([&] { return rs->canAskAichRecovery(f.hashes.aich); }, 15000), qPrintable(b.logText()));
    QVERIFY(!rs->canAskAichRecovery(QByteArray(20, '\x01')));   // only under the root it said
    QVERIFY(rs->askAichRecovery(1, f.hashes.aich));
    QVERIFY(!rs->canAskAichRecovery(f.hashes.aich));   // one at a time
    QVERIFY(!rs->askAichRecovery(2, f.hashes.aich));
    QVERIFY2(waitFor([&] { return got.count() > 0; }, 15000), qPrintable(a.logText() + QLatin1Char('\n') + b.logText()));
    QCOMPARE(got.first().at(0).toString(), mx::RangeSource::aichRecoveryKind());
    QCOMPARE(got.first().at(1).toLongLong(), qint64(1));
    const QList<QByteArray> entries = got.first().at(2).value<QList<QByteArray>>();
    QList<mx::hash::AichHasher::RecoveryHash> data;
    for (const QByteArray &e : entries) {
        QCOMPARE(e.size(), 24);
        data.append({qFromBigEndian<quint32>(e.constData()), e.mid(4)});
    }
    QList<QByteArray> blocks;
    QVERIFY(mx::hash::AichHasher::blocksFromRecoveryData(size, 1, data, f.hashes.aich, &blocks));
    QCOMPARE(blocks, fileBlocks(path, 1));
    QVERIFY(rs->canAskAichRecovery(f.hashes.aich));
    rs->close();
}

namespace {
// [aich-616] an eMule-like uploader on loopback that answers OP_AICHREQUEST as the row wants: it takes every file
// request (name, complete, its AICH root, the part hashes), queues the client, and answers the recovery request with
// answer(request) (empty: no answer at all)
struct AichUploader {
    QTcpServer server;
    RawPeer self{'\x6a'};
    QByteArray root;
    QList<QByteArray> partHashes;
    std::function<QByteArray(const QByteArray &)> answer;
    std::function<QByteArray(const QByteArray &)> before;   // [aich-616] r2 sent ahead of the answer (empty: nothing)
    QList<QByteArray> requests;
    int accepted = 0;   // [aich-616] r3 OP_ACCEPTUPLOADREQ from the node: we got an upload slot of it
    std::vector<std::unique_ptr<QTcpSocket>> conns;
    std::vector<std::unique_ptr<RawPeer>> readers;
    AichUploader()
    {
        self.aichVersion = 1;
        server.listen(QHostAddress::LocalHost, 0);
        self.listenPort = server.serverPort();
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            while (QTcpSocket *raw = server.nextPendingConnection()) {
                conns.emplace_back(raw);
                readers.push_back(std::make_unique<RawPeer>('\x6a'));
                RawPeer *rp = readers.back().get();
                auto read = [this, raw, rp] {
                    rp->take(raw);
                    while (!rp->got.isEmpty()) handle(raw, rp->got.takeFirst());
                };
                QObject::connect(raw, &QTcpSocket::readyRead, rp, read);
                read();
            }
        });
    }
    void handle(QTcpSocket *raw, const Pkt &p)
    {
        Reader r(p.payload);
        if (p.proto == PROT_EDONKEY && p.opcode == OP_HELLO) {
            RawPeer::sendOn(raw, PROT_EDONKEY, OP_HELLOANSWER, self.helloBody(false));
        } else if (p.proto == PROT_EMULE && (p.opcode == OP_MULTIPACKET || p.opcode == OP_MULTIPACKET_EXT)) {
            const QByteArray h = r.hash16();
            Writer w;
            w.hash16(h).u8(OP_REQFILENAMEANSWER).str16(QStringLiteral("Sample Show - Episode 12.bin")).u8(OP_FILESTATUS).u16(0);
            w.u8(OP_AICHFILEHASHANS).bytes(root);
            RawPeer::sendOn(raw, PROT_EMULE, OP_MULTIPACKETANSWER, w.take());
        } else if (p.proto == PROT_EDONKEY && p.opcode == OP_HASHSETREQUEST) {
            Writer w;
            w.hash16(r.hash16()).u16(quint16(partHashes.size()));
            for (const QByteArray &h : partHashes) w.bytes(h);
            RawPeer::sendOn(raw, PROT_EDONKEY, OP_HASHSETANSWER, w.take());
        } else if (p.proto == PROT_EDONKEY && p.opcode == OP_STARTUPLOADREQ) {
            Writer w;
            w.u16(5).bytes(QByteArray(10, '\0'));
            RawPeer::sendOn(raw, PROT_EMULE, OP_QUEUERANKING, w.take());
        } else if (p.proto == PROT_EDONKEY && p.opcode == OP_ACCEPTUPLOADREQ) {
            ++accepted;
        } else if (p.proto == PROT_EMULE && p.opcode == OP_AICHREQUEST) {
            requests << p.payload;
            const QByteArray first = before ? before(p.payload) : QByteArray();
            if (!first.isEmpty()) RawPeer::sendOn(raw, PROT_EMULE, OP_AICHANSWER, first);
            const QByteArray a = answer ? answer(p.payload) : QByteArray();
            if (!a.isEmpty()) RawPeer::sendOn(raw, PROT_EMULE, OP_AICHANSWER, a);
        }
    }
    void sendToAll(quint8 proto, quint8 opcode, const QByteArray &payload)
    {
        for (const auto &c : conns) if (c->state() == QAbstractSocket::ConnectedState) RawPeer::sendOn(c.get(), proto, opcode, payload);
    }
    void dropAll() { for (const auto &c : conns) c->abort(); }
};

// eMule's OP_AICHANSWER of part `part`: 16-bit identifiers (a file of at most 4 GiB) or 32-bit ones
QByteArray aichAnswerOf(const QByteArray &hash, int part, const QByteArray &root, const QList<mx::hash::AichHasher::RecoveryHash> &data, bool wide)
{
    Writer w;
    w.hash16(hash).u16(quint16(part)).bytes(root);
    if (wide) w.u16(0);
    w.u16(quint16(data.size()));
    for (const auto &h : data) {
        if (wide) w.u32(h.ident); else w.u16(quint16(h.ident));
        w.bytes(h.hash);
    }
    if (!wide) w.u16(0);
    return w.take();
}
} // namespace

// [aich-616] what a remote answers is untrusted: only an answer that names our file, the part and the root we asked
// with, with at most kMaxRecoveryHashes entries that are all there, is handed on (the engine then checks it against the
// root). "Not available", another part, file or root, too many entries, a truncated answer, no answer in time, a
// connection that closes: an empty answer (ask another). An answer nobody asked for: ignored. A file above 4 GiB: the
// 32-bit form, read and proven by the root
void TstEd2kShare::aichRecoveryAnswersChecked()
{
    Ed2kRangeSource::setAichAnswerMsForTests(1500);
    const auto restore = qScopeGuard([] { Ed2kRangeSource::setAichAnswerMsForTests(Ed2kRangeSource::kAichAnswerMs); });
    using RH = mx::hash::AichHasher::RecoveryHash;
    for (const bool large : {false, true}) {
        // a file of invented block hashes (no data is moved): 4 parts, or 447 parts above 4 GiB
        const qint64 size = large ? 446 * kPart + 777 : 3 * kPart + 4321;
        QList<QList<QByteArray>> blocks;
        for (qint64 at = 0; at < size; at += kPart) {
            QList<QByteArray> l;
            for (qint64 b = at; b < qMin(size, at + kPart); b += EMBLOCKSIZE)
                l << QCryptographicHash::hash(QByteArray::number(b) + "Sample Show - Episode 12.bin", QCryptographicHash::Sha1);
            blocks << l;
        }
        QList<QByteArray> aichParts, md4s;
        const QByteArray root = mx::hash::AichHasher::rootFromBlocks(blocks, size, &aichParts);
        for (qint64 p = 0; p < mx::hash::Ed2kHasher::partCount(size); ++p)
            md4s << QCryptographicHash::hash(QByteArray::number(p) + "md4", QCryptographicHash::Md4);
        mx::FileHashes h;
        h.ed2k = mx::hash::Ed2kHasher::fileHashFromParts(md4s);
        h.aich = root;
        const qint64 part = large ? 445 : 1;
        const QList<RH> good = mx::hash::AichHasher::partRecoveryData(size, part, aichParts, blocks.at(part), nullptr);
        QVERIFY(!good.isEmpty());
        const QByteArray goodAnswer = aichAnswerOf(h.ed2k, int(part), root, good, large);

        AichUploader up;
        up.root = root;
        up.partHashes = md4s;
        Node b;
        b.start();
        QVERIFY(waitFor([&] { return b.core()->tcpPort() != 0; }, 5000));
        mx::SearchSource src;
        src.net = mx::Net::ED2K;
        src.user.address = QStringLiteral("127.0.0.1:%1").arg(up.server.serverPort());
        b.core()->ensureDownload(QStringLiteral("dl"), h, size, QStringLiteral("Sample Show - Episode 12.bin"));
        std::unique_ptr<mx::RangeSource> rs(b.plugin.openSource(QStringLiteral("dl"), h, size, src));
        QVERIFY(rs);
        QSignalSpy got(rs.get(), &mx::RangeSource::hashSetReceived);
        rs->open();
        QVERIFY2(waitFor([&] { return rs->canAskAichRecovery(root); }, 15000), qPrintable(b.logText()));
        struct Case {
            const char *name;
            std::function<QByteArray(const QByteArray &)> answer;
            bool handedOn;
            std::function<QByteArray(const QByteArray &)> before = nullptr;
        };
        const QByteArray otherFile = aichAnswerOf(QByteArray(16, '\x33'), int(part), root, good, large);
        Writer bad600;
        bad600.hash16(h.ed2k).u16(quint16(part)).bytes(root).u16(600);
        for (int k = 0; k < 600; ++k) bad600.u16(quint16(2 + k)).bytes(QByteArray(20, 'z'));
        bad600.u16(0);
        const QByteArray tooMany = bad600.take();
        const QByteArray truncated = goodAnswer.left(16 + 2 + 20 + 2 + 3 * (large ? 24 : 22));
        const QList<Case> cases = {
            {"not available", [&](const QByteArray &) { return h.ed2k; }, false},
            {"another part", [&](const QByteArray &) { return aichAnswerOf(h.ed2k, int(part) - 1, root, good, large); }, false},
            // [aich-616] r2 an answer for another file is not ours (a late one for another download's source on the same
            // connection): ignored, our ask still waits; alone it ends by the time limit, followed by ours it is ours
            {"another file", [&](const QByteArray &) { return otherFile; }, false},
            {"another file, then ours", [&](const QByteArray &) { return goodAnswer; }, true, [&](const QByteArray &) { return otherFile; }},
            {"another root", [&](const QByteArray &) { return aichAnswerOf(h.ed2k, int(part), QByteArray(20, '\x44'), good, large); }, false},
            {"600 entries", [&](const QByteArray &) { return tooMany; }, false},
            {"truncated", [&](const QByteArray &) { return truncated; }, false},
            {"no answer", nullptr, false},
            {"good", [&](const QByteArray &) { return goodAnswer; }, true},
        };
        for (const Case &c : cases) {
            got.clear();
            up.answer = c.answer;
            up.before = c.before;
            QVERIFY2(waitFor([&] { return rs->canAskAichRecovery(root); }, 5000), c.name);
            QVERIFY(rs->askAichRecovery(part, root));
            QVERIFY2(waitFor([&] { return got.count() > 0; }, 8000), c.name);
            const QList<QByteArray> entries = got.first().at(2).value<QList<QByteArray>>();
            QCOMPARE(got.first().at(1).toLongLong(), part);
            QVERIFY2(entries.isEmpty() != c.handedOn, c.name);
            if (c.handedOn) {
                QList<RH> data;
                for (const QByteArray &e : entries) data.append({qFromBigEndian<quint32>(e.constData()), e.mid(4)});
                QList<QByteArray> proven;
                QVERIFY(mx::hash::AichHasher::blocksFromRecoveryData(size, part, data, root, &proven));
                QCOMPARE(proven, blocks.at(part));
            }
        }
        QCOMPARE(up.requests.size(), cases.size());
        QCOMPARE(up.requests.last(), aichRequest(h.ed2k, int(part), root));
        up.before = nullptr;
        auto connected = [&] {
            for (const auto &c : up.conns) if (c->state() == QAbstractSocket::ConnectedState) return true;
            return false;
        };
        // [aich-616] r3 our file, the part and root we asked last, after that ask: a late answer, ignored and not counted
        // (six of them, the connection stays). The two answers of another file above were unasked: one log line
        got.clear();
        for (int k = 0; k < 6; ++k) up.sendToAll(PROT_EMULE, OP_AICHANSWER, goodAnswer);
        QTest::qWait(500);
        QCOMPARE(got.count(), 0);
        QVERIFY(connected());
        QVERIFY2(b.logText().count(QStringLiteral("a late AICH answer for part")) == 1, qPrintable(b.logText()));
        const QString nobody = QStringLiteral("an AICH answer nobody asked for ignored");
        QVERIFY2(b.logText().count(nobody) == 1, qPrintable(b.logText()));
        if (!large) {
            // [aich-616] r3 three unasked answers, then an ask of ours answered: the count starts again, four more are not
            // five. The fifth after the answer, while an ask waits: the connection is closed, as eMule does at the first,
            // and the waiting ask fails (an empty answer)
            for (int k = 0; k < 3; ++k) up.sendToAll(PROT_EMULE, OP_AICHANSWER, otherFile);
            QTest::qWait(300);
            QVERIFY(connected());
            got.clear();
            up.answer = [&](const QByteArray &) { return goodAnswer; };
            QVERIFY(rs->askAichRecovery(part, root));
            QVERIFY(waitFor([&] { return got.count() > 0; }, 8000));
            QVERIFY(!got.first().at(2).value<QList<QByteArray>>().isEmpty());
            for (int k = 0; k < 4; ++k) up.sendToAll(PROT_EMULE, OP_AICHANSWER, otherFile);
            QTest::qWait(300);
            QVERIFY2(connected(), qPrintable(b.logText()));
            got.clear();
            up.answer = nullptr;
            QVERIFY(rs->askAichRecovery(part, root));
            up.sendToAll(PROT_EMULE, OP_AICHANSWER, otherFile);
            QVERIFY2(waitFor([&] { return !connected(); }, 5000), qPrintable(b.logText()));
            QVERIFY2(b.logText().contains(QStringLiteral("5 AICH answers nobody asked for: the connection is closed")), qPrintable(b.logText()));
            QCOMPARE(b.logText().count(nobody), 1);
        } else {
            got.clear();
            up.answer = nullptr;
            QVERIFY(rs->askAichRecovery(part, root));
            up.dropAll();   // the connection closes while an ask is pending: an empty answer
        }
        QVERIFY(waitFor([&] { return got.count() > 0; }, 8000));
        QVERIFY(got.first().at(2).value<QList<QByteArray>>().isEmpty());
        rs->close();
        if (large) continue;
        // [aich-616] r3 a connection an upload runs on is not closed for unasked answers (a fresh node and peer): the peer
        // gets an upload slot of a file the node shares, on the connection of our source, then sends six of them; one log line
        AichUploader up2;
        up2.root = root;
        up2.partHashes = md4s;
        Node c;
        c.start();
        QVERIFY(waitFor([&] { return c.core()->tcpPort() != 0; }, 5000));
        const mx::SharedFile shared = c.lib.addFile(makeFile(c.dir.filePath(QStringLiteral("Sample Show - Episode 13.bin")), 300000, 23));
        c.plugin.setSharedFiles(c.lib.sharedFiles());
        mx::SearchSource src2 = src;
        src2.user.address = QStringLiteral("127.0.0.1:%1").arg(up2.server.serverPort());
        c.core()->ensureDownload(QStringLiteral("dl"), h, size, QStringLiteral("Sample Show - Episode 12.bin"));
        std::unique_ptr<mx::RangeSource> rs2(c.plugin.openSource(QStringLiteral("dl"), h, size, src2));
        QVERIFY(rs2);
        rs2->open();
        QVERIFY2(waitFor([&] { return rs2->canAskAichRecovery(root); }, 15000), qPrintable(c.logText()));
        QVERIFY(!up2.conns.empty());
        QTcpSocket *conn2 = up2.conns.back().get();
        Writer q;
        q.hash16(shared.hashes.ed2k);
        RawPeer::sendOn(conn2, PROT_EDONKEY, OP_SETREQFILEID, q.data());
        RawPeer::sendOn(conn2, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
        QVERIFY2(waitFor([&] { return up2.accepted > 0; }, 5000), qPrintable(c.logText()));
        for (int k = 0; k < 6; ++k) RawPeer::sendOn(conn2, PROT_EMULE, OP_AICHANSWER, otherFile);
        QTest::qWait(500);
        QVERIFY2(conn2->state() == QAbstractSocket::ConnectedState, qPrintable(c.logText()));
        QVERIFY2(c.logText().count(QStringLiteral("AICH answers nobody asked for are ignored, the connection is kept open or in use")) == 1,
                 qPrintable(c.logText()));
        rs2->close();
    }
}

QTEST_GUILESS_MAIN(TstEd2kShare)
#include "tst_ed2k_share.moc"

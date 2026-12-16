// SPDX-License-Identifier: GPL-3.0-or-later
// Kad (eMule Kademlia 2) tests: IDs, wire codecs, obfuscation vectors, routing rules, nodes.dat,
// keywords, index, lookups on a simulated 200-node network, and real plugin instances on loopback.
#include "ed2k_core.h"
#include "mx/net_policy.h"
#include "ed2k_opcodes.h"
#include "ed2k_peer.h"
#include "ed2k_plugin_impl.h"
#include "ed2k_search.h"
#include "ed2k_source.h"
#include "ed2k_upload.h"
#include "kad/kad_index.h"
#include "kad/kad_node.h"
#include "kad/kad_plugin.h"
#include "kad/kad_routing.h"
#include "kad/kad_search.h"
#include "kad/kad_wire.h"
#include "test_support.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QElapsedTimer>
#include <QtCore/QRandomGenerator>
#include <QtCore/QTemporaryDir>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QtTest>
#include <algorithm>
#include <map>

using namespace mx::ed2k;
using namespace mx::ed2k::kad;

class TstKad : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void kadId();
    void obfuscationVectors();
    void obfuscationRoundTrip();
    void framing();
    void tags();
    void messages();
    void keywords_data();
    void keywords();
    void searchPlan();
    void routingRules();
    void routingSplitAndAging();
    void estimateUsersCost();   // [iss-7]
    void nodesDat();
    void index();
    void fuzzParsers();
    void simulatedNetwork();
    void udpTestTimesOutWithoutTester();   // [iss-17]
    void udpTestLookupOncePerTest();   // [kad-3]
    void tcpAckOnOurConnectionNotCounted();   // [kad-2]
    void sparseNetworkLookupsBackOff();   // [kad-2]
    void sparseLookupsAfterOffline();   // [kad-2]
    void loopbackPlugins_data();
    void loopbackPlugins();
    void firewalledWithoutBuddyPublishesNothing();   // [iss-11]
    void buddySearchWithoutOffer();   // [iss-11] L-c
    void callbackFromAnAMuleDownloader();   // [kad-4]
    void tcpAckConnectionDirection();   // [kad-2]
    void udpReask();
    void partialFileSharing();
    // [share-kad]
    void buddySearchOtherTargets();
    void buddySearchPaceAndCap();
    void buddyConnectFailedTriesNext();
    void buddyOfferRefusedByThePlugin();
    void keywordPacketsPerNode_data();
    void keywordPacketsPerNode();
    void publishStateSurvivesRestart();
    void buddyChangeRepublishOrder();
    void publishStateReasons();
    void largeLibraryKeptAlive();
    void storeLookupsKeepNodesUnderTheirLimit();
    void callbackForPartFile();   // [share-ed2k] 1c
};

void TstKad::initTestCase()
{
    mx::registerMetaTypes();
}

static QByteArray hx(const char *s) { return QByteArray::fromHex(s); }

void TstKad::kadId()
{
    // MD4("ubuntu") = a5d7852a264d406b2d682a4aa88fb6d1 (pure-Python MD4); Kad reads it big-endian
    const KadId k = kadKeywordHash(QStringLiteral("ubuntu"));
    QCOMPARE(k.toHex(), QStringLiteral("A5D7852A264D406B2D682A4AA88FB6D1"));
    QCOMPARE(k.toWire(), hx("2a85d7a56b404d264a2a682dd1b68fa8"));
    QCOMPARE(KadId::fromWire(k.toWire()), k);
    QCOMPARE(KadId::fromHash(k.toHash()), k);
    QCOMPARE(k.toHash(), hx("a5d7852a264d406b2d682a4aa88fb6d1"));
    const KadId a(0x80000000u, 0, 0, 1), b(0, 0, 0, 3);
    QCOMPARE(a.bit(0), 1);
    QCOMPARE(a.bit(1), 0);
    QCOMPARE(a.bit(127), 1);
    QCOMPARE((a ^ b), KadId(0x80000000u, 0, 0, 2));
    QVERIFY(b < a);
    QCOMPARE(KadId(0, 0, 0, 1).shiftedLeft(127), KadId(0x80000000u, 0, 0, 0));
    QCOMPARE(KadId(0, 0, 0, 0xFFFFFFFFu).plus(1), KadId(0, 0, 1, 0));
    QCOMPARE(KadId(0, 0x00010000, 0, 0).leadingZeros(), 47);
    QCOMPARE(KadId().leadingZeros(), 128);
    const KadId p = KadId::randomWithPrefix(KadId(0xF0000000u, 0, 0, 0), 4);
    QCOMPARE(p.chunk(0) >> 28, 0xFu);
    QCOMPARE((KadId::allOnes() ^ KadId::allOnes()), KadId());
}

void TstKad::obfuscationVectors()
{
    // vectors from an independent Python implementation of eMule's EncryptedDatagramSocket
    QCOMPARE(udpVerifyKey(0x12345678, ipFromString(QStringLiteral("1.2.3.4"))), 0xf2e6c8b0u);
    ObfuscationParams prm;
    prm.fixed = true;
    prm.randomKeyPart = 0x1234;
    prm.marker = 0x5C;
    const KadId tid = KadId::fromWire(hx("000102030405060708090a0b0c0d0e0f"));
    QCOMPARE(obfuscateKad(hx("e460"), &tid, 0, 0x11223344, prm).toHex(), QByteArray("5c34128b6debd68df443b64836e2c0c88992"));
    prm.randomKeyPart = 0xBEEF;
    prm.marker = 0x40;
    QCOMPARE(obfuscateKad(hx("e4613412"), nullptr, 0xA1B2C3D4, 0x01020304, prm).toHex(),
             QByteArray("42efbe3759f2a7ac98d1594745d75076ea434b72"));
    prm.randomKeyPart = 0x0102;
    prm.marker = 0x80;
    QCOMPARE(obfuscateEd2k(hx("c590a0a1a2a3a4a5a6a7a8a9aaabacadaeaf"), hx("101112131415161718191a1b1c1d1e1f"),
                           ipFromString(QStringLiteral("1.2.3.4")), prm).toHex(),
             QByteArray("8102019f9cc5e7d2273e9ec9af60e115e75717348e7be3d243b4"));
}

void TstKad::obfuscationRoundTrip()
{
    const KadId me = KadId::random();
    const QByteArray uh = generateUserHash();
    const quint32 sender = ipFromString(QStringLiteral("5.6.7.8"));
    const quint32 base = 0x5555AAAA;
    const QByteArray plain = kadFrame(KADEMLIA2_PING, QByteArray());
    // by NodeID
    Deobfuscated d = deobfuscate(obfuscateKad(plain, &me, 0, 77), &me, uh, sender, udpVerifyKey(base, sender));
    QVERIFY(d.obfuscated && d.kad && !d.viaReceiverKey);
    QCOMPARE(d.plain, plain);
    QCOMPARE(d.senderVerifyKey, 77u);
    // by receiver key (the key we gave the sender earlier = our verify key for its IP)
    const quint32 rk = udpVerifyKey(base, sender);
    d = deobfuscate(obfuscateKad(plain, nullptr, rk, 99), &me, uh, sender, rk);
    QVERIFY(d.obfuscated && d.kad && d.viaReceiverKey);
    QCOMPARE(d.receiverVerifyKey, rk);
    QCOMPARE(d.plain, plain);
    // eD2k client datagram keyed by our user hash and the sender's IP
    const QByteArray c5 = QByteArray::fromHex("c590") + QByteArray(16, 'x');
    d = deobfuscate(obfuscateEd2k(c5, uh, sender), &me, uh, sender, rk);
    QVERIFY(d.obfuscated && !d.kad);
    QCOMPARE(d.plain, c5);
    // wrong key / plain / garbage pass through untouched
    const KadId other = KadId::random();
    d = deobfuscate(obfuscateKad(plain, &other, 0, 1), &me, uh, sender, rk);
    QVERIFY(!d.obfuscated);
    d = deobfuscate(plain, &me, uh, sender, rk);
    QVERIFY(!d.obfuscated);
    QCOMPARE(d.plain, plain);
    for (int i = 0; i < 2000; ++i) {
        QByteArray junk(int(QRandomGenerator::global()->bounded(40)), '\0');
        for (auto &c : junk) c = char(QRandomGenerator::global()->bounded(256));
        deobfuscate(junk, &me, uh, sender, rk);
    }
    for (int m = 0; m < 256; ++m) QVERIFY(!isProtocolMarker(quint8(obfuscateKad(plain, &me, 0, 0)[0])));
}

void TstKad::framing()
{
    quint8 op = 0;
    QByteArray pl;
    QVERIFY(kadUnframe(kadFrame(0x21, QByteArray(10, 'a')), &op, &pl));
    QCOMPARE(op, quint8(0x21));
    QCOMPARE(pl, QByteArray(10, 'a'));
    const QByteArray big(3000, 'z');
    const QByteArray packed = kadFrame(0x3B, big);
    QCOMPARE(quint8(packed[0]), PROT_KADPACK);
    QVERIFY(packed.size() < 200);
    QVERIFY(kadUnframe(packed, &op, &pl));
    QCOMPARE(pl, big);
    // zip bomb: 4 MB of zeros packed into a small datagram is refused
    QByteArray bomb;
    bomb.append(char(PROT_KADPACK)).append(char(0x3B)).append(zlibCompress(QByteArray(4 * 1024 * 1024, '\0'), 9));
    QVERIFY(bomb.size() < KAD_MAX_DATAGRAM);
    QVERIFY(!kadUnframe(bomb, &op, &pl));
    QVERIFY(!kadUnframe(QByteArray("\xE4"), &op, &pl));
    QVERIFY(!kadUnframe(QByteArray("\xC5\x01"), &op, &pl));
}

void TstKad::tags()
{
    TagList t;
    t << Tag::makeStr(TAG_FILENAME, QStringLiteral("Größe test.avi")) << Tag::makeInt(TAG_FILESIZE, 200) << Tag::makeInt(TAG_SOURCES, 70000)
      << Tag::makeInt(TAG_MEDIA_LENGTH, 0x1FFFFFFFFull);
    Tag b; b.type = TAGTYPE_BSOB; b.id = TAG_KADAICHHASHPUB; b.blob = QByteArray(20, 'A');
    t << b;
    Writer w;
    writeKadTagList(w, t);
    // known encoding of the first two tags: <type><len 2><name><value>, ints shrunk
    QVERIFY(w.data().startsWith(QByteArray::fromHex("05") + QByteArray::fromHex("020100") + QByteArray("\x01", 1)));
    QVERIFY(w.data().contains(QByteArray::fromHex("09010002c8")));   // UINT8 FILESIZE 200
    Reader r(w.data());
    TagList back;
    QVERIFY(readKadTagList(r, &back));
    QCOMPARE(back.size(), 5);
    QCOMPARE(kadTagStr(back, TAG_FILENAME), QStringLiteral("Größe test.avi"));
    QCOMPARE(kadTagInt(back, TAG_FILESIZE), quint64(200));
    QCOMPARE(kadTagInt(back, TAG_SOURCES), quint64(70000));
    QCOMPARE(kadTagInt(back, TAG_MEDIA_LENGTH), 0x1FFFFFFFFull);
    QCOMPARE(kadTag(back, TAG_KADAICHHASHPUB)->blob, QByteArray(20, 'A'));
    // 64-bit size as an 8-byte BSOB
    Tag s; s.type = TAGTYPE_BSOB; s.id = TAG_FILESIZE;
    Writer w8; w8.u64(5000000000ull); s.blob = w8.take();
    QCOMPARE(kadTagFileSize({s}), 5000000000ull);
}

void TstKad::messages()
{
    const KadId a = KadId::random(), b = KadId::random();
    KadPeer p; p.id = b; p.ip = 0x01020304; p.udpPort = 4672; p.tcpPort = 4662; p.version = 9;
    {
        HelloMsg h; h.id = a; h.tcpPort = 4662; h.version = 9; h.hasMisc = true; h.misc = 5; h.udpPortTag = 5555;
        HelloMsg o; QVERIFY(decodeHello(encodeHello(h), &o));
        QCOMPARE(o.id, a); QCOMPARE(o.tcpPort, quint16(4662)); QCOMPARE(o.version, quint8(9));
        QVERIFY(o.hasMisc); QCOMPARE(o.misc, quint8(5)); QCOMPARE(o.udpPortTag, quint16(5555));
        QVERIFY(!decodeHello(encodeHello(h).left(10), &o));
    }
    {
        BootstrapRes r; r.id = a; r.tcpPort = 1; r.version = 9; r.contacts = {p, p};
        BootstrapRes o; QVERIFY(decodeBootstrapRes(encodeBootstrapRes(r), &o));
        QCOMPARE(o.contacts.size(), 2); QCOMPARE(o.contacts[1].ip, p.ip); QCOMPARE(o.contacts[1].id, b);
        QVERIFY(!decodeBootstrapRes(encodeBootstrapRes(r) + "x", &o));
    }
    {
        KadReq q; q.type = 11; q.target = a; q.receiver = b;
        KadReq o; QVERIFY(decodeKadReq(encodeKadReq(q), &o)); QCOMPARE(o.target, a); QCOMPARE(o.receiver, b); QCOMPARE(o.type, quint8(11));
        QCOMPARE(encodeKadReq(q).size(), 33);
        KadRes r; r.target = a; r.contacts = {p};
        KadRes ro; QVERIFY(decodeKadRes(encodeKadRes(r), &ro)); QCOMPARE(ro.contacts.size(), 1);
        QVERIFY(!decodeKadRes(encodeKadRes(r).left(30), &ro));
    }
    {
        SearchKeyReq q; q.target = a; q.tree = QByteArray::fromHex("0104006d696e74");
        const QByteArray e = encodeSearchKeyReq(q);
        QCOMPARE(quint8(e[17]) & 0x80, 0x80);
        SearchKeyReq o; QVERIFY(decodeSearchKeyReq(e, &o)); QCOMPARE(o.tree, q.tree);
        SearchSourceReq s; s.target = b; s.size = 5000000000ull;
        SearchSourceReq so; QVERIFY(decodeSearchSourceReq(encodeSearchSourceReq(s), &so)); QCOMPARE(so.size, s.size);
    }
    {
        SearchRes r; r.sender = a; r.target = b;
        r.results.append({a, {Tag::makeStr(TAG_FILENAME, QStringLiteral("x.iso")), Tag::makeInt(TAG_FILESIZE, 1234)}});
        SearchRes o; QVERIFY(decodeSearchRes(encodeSearchRes(r), &o));
        QCOMPARE(o.results.size(), 1); QCOMPARE(kadTagStr(o.results[0].tags, TAG_FILENAME), QStringLiteral("x.iso"));
    }
    {
        PublishKeyReq q; q.keyword = a; q.entries.append({b, {Tag::makeStr(TAG_FILENAME, QStringLiteral("n"))}});
        PublishKeyReq o; QVERIFY(decodePublishKeyReq(encodePublishKeyReq(q), &o)); QCOMPARE(o.entries[0].file, b);
        PublishSourceReq s; s.file = a; s.source = b; s.tags = {Tag::makeInt(TAG_SOURCETYPE, 1)};
        PublishSourceReq so; QVERIFY(decodePublishSourceReq(encodePublishSourceReq(s), &so)); QCOMPARE(so.source, b);
        PublishRes r; r.target = a; r.load = 42;
        PublishRes ro; QVERIFY(decodePublishRes(encodePublishRes(r), &ro)); QCOMPARE(ro.load, quint8(42)); QVERIFY(!ro.hasOptions);
    }
    {
        Firewalled2Req f; f.tcpPort = 4662; f.userHash = a; f.connectOptions = 3;
        Firewalled2Req o; QVERIFY(decodeFirewalled2Req(encodeFirewalled2Req(f), &o)); QCOMPARE(o.userHash, a);
        QVERIFY(decodeFirewalled2Req(QByteArray::fromHex("3612"), &o)); QCOMPARE(o.tcpPort, quint16(0x1236));
        FindBuddyReq fb; fb.buddyId = a; fb.userHash = b; fb.tcpPort = 7;
        FindBuddyReq fo; QVERIFY(decodeFindBuddyReq(encodeFindBuddyReq(fb), &fo)); QCOMPARE(fo.tcpPort, quint16(7));
        FindBuddyRes br; br.check = a; br.userHash = b; br.tcpPort = 9; br.hasOptions = true; br.connectOptions = 1;
        FindBuddyRes bo; QVERIFY(decodeFindBuddyRes(encodeFindBuddyRes(br), &bo)); QVERIFY(bo.hasOptions);
        CallbackReq c; c.buddyId = a; c.fileId = b; c.tcpPort = 11;
        CallbackReq co; QVERIFY(decodeCallbackReq(encodeCallbackReq(c), &co)); QCOMPARE(co.fileId, b);
        FirewallUdpMsg m; m.error = 1; m.port = 4672;
        FirewallUdpMsg mo; QVERIFY(decodeFirewallUdp(encodeFirewallUdp(m), &mo)); QCOMPARE(mo.port, quint16(4672));
    }
}

void TstKad::keywords_data()
{
    QTest::addColumn<QString>("in");
    QTest::addColumn<QStringList>("words");
    QTest::newRow("iso") << QStringLiteral("Ubuntu-22.04 Desktop.iso") << QStringList{QStringLiteral("ubuntu"), QStringLiteral("desktop")};
    QTest::newRow("two") << QStringLiteral("linux mint") << QStringList{QStringLiteral("linux"), QStringLiteral("mint")};
    QTest::newRow("short") << QStringLiteral("a.b.c") << QStringList{};
    QTest::newRow("dup") << QStringLiteral("fooo bar fooo") << QStringList{QStringLiteral("bar"), QStringLiteral("fooo")};
    // eMule quirk: a trailing 3-character word counts as extension even when it is a repeated word
    QTest::newRow("dup3") << QStringLiteral("foo bar foo") << QStringList{QStringLiteral("bar")};
    QTest::newRow("ext") << QStringLiteral("song.mp3") << QStringList{QStringLiteral("song")};
    QTest::newRow("single3") << QStringLiteral("mp3") << QStringList{QStringLiteral("mp3")};
    QTest::newRow("utf8") << QStringLiteral("Über äb ab") << QStringList{QStringLiteral("über"), QStringLiteral("äb")};
    QTest::newRow("trailing") << QStringLiteral("abc def.") << QStringList{QStringLiteral("abc"), QStringLiteral("def")};
    QTest::newRow("brackets") << QStringLiteral("[Group] Some_Show (2020) {x265}!?") << QStringList{QStringLiteral("group"), QStringLiteral("some"), QStringLiteral("show"), QStringLiteral("2020"), QStringLiteral("x265")};
}

void TstKad::keywords()
{
    QFETCH(QString, in);
    QFETCH(QStringList, words);
    QCOMPARE(kadGetWords(in), words);
}

void TstKad::searchPlan()
{
    mx::SearchQuery q;
    q.text = QStringLiteral("linux mint");
    KadQueryPlan p = planKadSearch(q);
    QVERIFY(p.error.isEmpty());
    QCOMPARE(p.lookups.size(), 2);
    QCOMPARE(p.lookups[0].keyword, QStringLiteral("linux"));   // longest first
    QCOMPARE(p.lookups[0].target, kadKeywordHash(QStringLiteral("linux")));
    QCOMPARE(p.lookups[0].tree, QByteArray::fromHex("010400") + QByteArray("mint"));   // remaining word only
    QCOMPARE(p.lookups[1].keyword, QStringLiteral("mint"));
    QCOMPARE(p.lookups[1].tree, QByteArray::fromHex("010500") + QByteArray("linux"));
    q.text = QStringLiteral("ubuntu");
    q.type = mx::MediaType::Video;
    q.minSize = 1000;
    p = planKadSearch(q);
    QCOMPARE(p.lookups.size(), 1);
    // AND(type=Video, size > 999)
    QCOMPARE(p.lookups[0].tree.toHex(), QByteArray("0000") + QByteArray("02") + QByteArray("0500") + QByteArray("Video").toHex()
             + QByteArray("010003") + QByteArray("03") + QByteArray("e7030000") + QByteArray("01") + QByteArray("010002"));
    q = mx::SearchQuery();
    q.text = QStringLiteral("velorine OR gooseberry");
    p = planKadSearch(q);
    QCOMPARE(p.lookups.size(), 2);
    q.text = QStringLiteral("ab");
    p = planKadSearch(q);
    QVERIFY(!p.error.isEmpty());
    // local filter
    q = mx::SearchQuery();
    q.text = QStringLiteral("linux -beta");
    q.extension = QStringLiteral("iso");
    p = planKadSearch(q);
    QVERIFY(kadResultMatches(q, p.expr, QStringLiteral("Linux-Mint 22.iso"), 100, QString(), -1));
    QVERIFY(!kadResultMatches(q, p.expr, QStringLiteral("Linux Mint beta.iso"), 100, QString(), -1));
    QVERIFY(!kadResultMatches(q, p.expr, QStringLiteral("Linux Mint.zip"), 100, QString(), -1));
    // [ui-f] the shared type rule: the extension decides, several extensions, bitrate limits
    q = mx::SearchQuery();
    q.text = QStringLiteral("sintel");
    p = planKadSearch(q);
    mx::FileTypeFilter::fromCode(QStringLiteral("video")).applyTo(q);
    QVERIFY(kadResultMatches(q, p.expr, QStringLiteral("Sintel.2010.720p.mkv"), 100, QStringLiteral("Video"), -1));
    QVERIFY(!kadResultMatches(q, p.expr, QStringLiteral("Sintel.exe"), 100, QStringLiteral("Video"), -1));   // a fake "Video"
    QVERIFY(kadResultMatches(q, p.expr, QStringLiteral("Sintel trailer"), 100, QStringLiteral("Video"), -1));  // no extension: the tag
    mx::FileTypeFilter::fromCode(QStringLiteral("software")).applyTo(q);
    QVERIFY(kadResultMatches(q, p.expr, QStringLiteral("Sintel DVD.iso"), 100, QStringLiteral("Pro"), -1));
    QVERIFY(!kadResultMatches(q, p.expr, QStringLiteral("Sintel.zip"), 100, QStringLiteral("Pro"), -1));   // an archive
    mx::FileTypeFilter::fromCode(QStringLiteral("lossless")).applyTo(q);
    QVERIFY(kadResultMatches(q, p.expr, QStringLiteral("Sintel Fan Remix.flac"), 100, QStringLiteral("Audio"), -1));
    QVERIFY(!kadResultMatches(q, p.expr, QStringLiteral("Sintel Fan Remix.mp3"), 100, QStringLiteral("Audio"), -1));
    mx::FileTypeFilter::fromCode(QStringLiteral("audio:max:128")).applyTo(q);
    QVERIFY(kadResultMatches(q, p.expr, QStringLiteral("Sintel Fan Remix.mp3"), 100, QStringLiteral("Audio"), 128));
    QVERIFY(!kadResultMatches(q, p.expr, QStringLiteral("Sintel Fan Remix.mp3"), 100, QStringLiteral("Audio"), 320));
    // index-side tree evaluation agrees
    bool valid = false;
    QVERIFY(KadIndex::treeMatches(QByteArray::fromHex("010400") + "mint", QStringLiteral("linux mint 22"), {}, &valid));
    QVERIFY(valid);
    QVERIFY(!KadIndex::treeMatches(QByteArray::fromHex("010400") + "mint", QStringLiteral("linux 22"), {}, &valid));
}

static KadPeer peerAt(quint32 ip, const KadId &id, quint16 port = 4672)
{
    KadPeer p; p.id = id; p.ip = ip; p.udpPort = port; p.tcpPort = 4662; p.version = 9; return p;
}

void TstKad::routingRules()
{
    const KadId me = KadId::random();
    RoutingTable t(me);
    const qint64 now = 1700000000;
    bool v = true;
    QVERIFY(t.add(peerAt(0x14010101, KadId::random()), 0, 0, v, false, false, now));
    v = true;
    // a second KadID on the same IP is refused (1 contact per IP)
    QVERIFY(!t.add(peerAt(0x14010101, KadId::random(), 5000), 0, 0, v, false, false, now));
    // private and bad addresses are refused without LAN mode
    v = true;
    QVERIFY(!t.add(peerAt(0x0A000001, KadId::random()), 0, 0, v, false, false, now));
    QVERIFY(!t.add(peerAt(0x7F000001, KadId::random()), 0, 0, v, false, false, now));
    QVERIFY(!t.add(peerAt(0x14010102, KadId::random(), 0), 0, 0, v, false, false, now));
    // our own ID and Kad1 contacts are refused
    QVERIFY(!t.add(peerAt(0x14010103, me), 0, 0, v, false, false, now));
    KadPeer k1 = peerAt(0x14010104, KadId::random()); k1.version = 1;
    QVERIFY(!t.add(k1, 0, 0, v, false, false, now));
    // ≤ 2 per /24 in one bin (root bin holds everything for now): the first was 20.1.1.1
    QVERIFY(t.add(peerAt(0x14010105, KadId::random()), 0, 0, v, false, false, now));
    QVERIFY(!t.add(peerAt(0x14010106, KadId::random()), 0, 0, v, false, false, now));
    // ≤ 10 per /24 globally: fill many bins with contacts of 30.0.0.x spread over the ID space
    RoutingTable g(me);
    int added = 0;
    for (int i = 1; i <= 200; ++i) {
        // IDs at increasing distance so they land in different bins
        KadId id = me ^ KadId(0, 0, 0, quint32(i)).shiftedLeft(127 - (i % 120));
        bool vv = true;
        if (g.add(peerAt(0x1E000000u | quint32(i), id), 0, 0, vv, false, false, now)) ++added;
    }
    QVERIFY2(added <= 10, qPrintable(QString::number(added)));
    // LAN mode: subnet rules do not apply, same-IP switch for loopback tests
    RoutingOptions lan;
    lan.allowLan = true;
    lan.allowSameIp = true;
    RoutingTable l(me, lan);
    int lanAdded = 0;
    for (int i = 0; i < 30; ++i) { bool vv = true; if (l.add(peerAt(0x7F000001, KadId::random(), quint16(5000 + i)), 0, 0, vv, false, false, now)) ++lanAdded; }
    QVERIFY(lanAdded >= 10);
    // updates need the sender key we know
    const KadId kid = KadId::random();
    bool vk = true;
    QVERIFY(t.add(peerAt(0x15010101, kid), 1234, 0x01020304, vk, false, true, now, 0x01020304));
    bool vu = false;
    QVERIFY(!t.add(peerAt(0x15010102, kid), 9999, 0x01020304, vu, true, true, now + 5, 0x01020304));   // wrong key: no hijack
    QCOMPARE(t.find(kid)->ip, 0x15010101u);
    QVERIFY(t.add(peerAt(0x15010103, kid), 1234, 0x01020304, vu, true, true, now + 5, 0x01020304));     // right key: IP update
    QCOMPARE(t.find(kid)->ip, 0x15010103u);
    QVERIFY(t.verify(kid, 0x15010103));
    QVERIFY(!t.verify(kid, 0x15010101));
}

void TstKad::routingSplitAndAging()
{
    const KadId me = KadId::random();
    RoutingTable t(me);
    qint64 now = 1700000000;
    int added = 0;
    for (int i = 0; i < 3000; ++i) {
        bool v = true;
        if (t.add(peerAt(0x20000001u + (quint32(i) << 8), KadId::random()), 0, 0, v, false, false, now)) ++added;
    }
    // random IDs: bins split only near our ID (index < KK or level < KBASE), the table stays small
    QVERIFY2(t.count() > 60 && t.count() < 400, qPrintable(QString::number(t.count())));
    QCOMPARE(t.count(), added);
    QVERIFY(t.zoneCount() > 8);
    QVERIFY(t.maxDepth() <= 20);
    // contacts very close to us are always accepted (deep splits around our own ID)
    int close = 0;
    for (int i = 0; i < 20; ++i) {
        KadId id = me ^ KadId(0, 0, 0, quint32(i + 1));
        bool v = true;
        if (t.add(peerAt(0x40000001u + (quint32(i) << 8), id), 0, 0, v, false, false, now)) ++close;
    }
    QVERIFY2(close >= 10, qPrintable(QString::number(close)));
    QVERIFY(t.estimateUsers() > 100);
    // closest() is sorted by distance and returns verified contacts
    const KadId target = KadId::random();
    const QList<KadPeer> c = t.closest(target, 3, 10);
    QCOMPARE(c.size(), 10);
    for (int i = 1; i < c.size(); ++i) QVERIFY((c[i - 1].id ^ target) < (c[i].id ^ target));
    QVERIFY(t.bootstrapContacts(20).size() == 20);
    // aging: a silent contact gets probed by HELLO, becomes type 4 and is dropped
    RoutingTable a(me);
    bool v = true;
    const KadId x = KadId::random();
    a.add(peerAt(0x50000001, x), 0, 0, v, false, false, now);
    QCOMPARE(a.find(x)->type, 3);
    int hellos = 0;
    auto hello = [&](const Contact &) { ++hellos; };
    auto lookup = [&](const KadId &) {};
    for (int s = 0; s < 600; ++s) a.onTimers(now + s, false, hello, lookup);
    QVERIFY(hellos >= 1);
    QCOMPARE(a.count(), 0);
    // an answering contact (update) becomes type 2 and stays
    RoutingTable b(me);
    v = true;
    b.add(peerAt(0x50000002, x), 0, 0, v, false, false, now);
    for (int s = 0; s < 600; ++s) {
        b.onTimers(now + s, false, [&](const Contact &ct) { bool vv = true; b.add(ct.peer(), 0, 0, vv, true, true, now + s); }, lookup);
    }
    QCOMPARE(b.count(), 1);
    QVERIFY(b.find(x)->type <= 2);
}

// [iss-7] what one users estimate costs on a full table (KadNode::estimatedUsers keeps it 10 s; the
// status was asked for it about once a second and more often on every Kad event)
void TstKad::estimateUsersCost()
{
    const KadId me = KadId::random();
    RoutingTable t(me);
    const qint64 now = 1700000000;
    // contacts at every distance from us: the table splits deep and holds about as many as eMule's
    for (int i = 0; i < 20000; ++i) {
        const int keep = 1 + int(QRandomGenerator::global()->bounded(40));
        const KadId id = KadId::randomWithPrefix(me, keep);   // the first `keep` bits as ours
        bool v = true;
        t.add(peerAt(0x20000001u + (quint32(i) << 8), id), 0, 0, v, false, false, now);
    }
    QVERIFY2(t.count() > 500, qPrintable(QString::number(t.count())));
    QElapsedTimer el;
    el.start();
    quint32 sink = 0;
    const int n = 2000;
    for (int i = 0; i < n; ++i) sink ^= t.estimateUsers();
    const double us = double(el.nsecsElapsed()) / 1000.0 / n;
    qInfo("estimateUsers: %d contacts, %d zones, %.1f us per call (%u)", t.count(), t.zoneCount(), us, sink);
}

void TstKad::nodesDat()
{
    QList<NodesDatEntry> in;
    for (int i = 0; i < 25; ++i) {
        NodesDatEntry e;
        e.peer = peerAt(0x60000001u + quint32(i), KadId::random(), quint16(4000 + i));
        e.udpKey = quint32(i * 7 + 1);
        e.udpKeyIp = 0x01020304;
        e.verified = i % 2;
        in << e;
    }
    const QByteArray v2 = writeNodesDat(in);
    QCOMPARE(v2.size(), 12 + 34 * 25);
    NodesDat nd;
    QVERIFY(parseNodesDat(v2, &nd));
    QCOMPARE(nd.version, 2);
    QCOMPARE(nd.entries.size(), 25);
    for (int i = 0; i < 25; ++i) {
        QCOMPARE(nd.entries[i].peer.id, in[i].peer.id);
        QCOMPARE(nd.entries[i].peer.udpPort, in[i].peer.udpPort);
        QCOMPARE(nd.entries[i].udpKey, in[i].udpKey);
        QCOMPARE(nd.entries[i].verified, in[i].verified);
    }
    // v0: <count><id ip udp tcp type>
    Writer w0;
    w0.u32(2);
    for (int i = 0; i < 2; ++i) { writePeer(w0, in[i].peer); }
    QVERIFY(parseNodesDat(w0.data(), &nd));
    QCOMPARE(nd.version, 0);
    QCOMPARE(nd.entries[1].peer.ip, in[1].peer.ip);
    QCOMPARE(nd.entries[1].type, quint8(9));   // the version byte position is the type in v0
    // v1
    Writer w1;
    w1.u32(0).u32(1).u32(3);
    for (int i = 0; i < 3; ++i) writePeer(w1, in[i].peer);
    QVERIFY(parseNodesDat(w1.data(), &nd));
    QCOMPARE(nd.version, 1);
    QCOMPARE(nd.entries[2].peer.version, quint8(9));
    // v3 bootstrap edition
    Writer w3;
    w3.u32(0).u32(3).u32(1).u32(4);
    for (int i = 0; i < 4; ++i) writePeer(w3, in[i].peer);
    QVERIFY(parseNodesDat(w3.data(), &nd));
    QVERIFY(nd.bootstrapOnly);
    QCOMPARE(nd.entries.size(), 4);
    // broken files
    QVERIFY(!parseNodesDat(v2.left(40), &nd));
    QVERIFY(!parseNodesDat(QByteArray(), &nd));
    QVERIFY(!parseNodesDat(w3.data().left(w3.size() - 1), &nd));
    Writer bad; bad.u32(0).u32(7).u32(1);
    QVERIFY(!parseNodesDat(bad.data(), &nd));
}

void TstKad::index()
{
    KadIndex ix;
    const KadId kw = kadKeywordHash(QStringLiteral("ubuntu")), f1 = KadId::random(), f2 = KadId::random();
    const qint64 now = 1700000000;
    quint8 load = 0;
    QVERIFY(ix.addKeyword(kw, f1, 0x01020304, {Tag::makeStr(TAG_FILENAME, QStringLiteral("ubuntu desktop.iso")), Tag::makeInt(TAG_FILESIZE, 1000),
                                               Tag::makeStr(TAG_FILETYPE, QStringLiteral("Pro"))}, now, &load));
    QVERIFY(ix.addKeyword(kw, f2, 0x05060708, {Tag::makeStr(TAG_FILENAME, QStringLiteral("ubuntu server.iso")), Tag::makeInt(TAG_FILESIZE, 2000)}, now, &load));
    QVERIFY(!ix.addKeyword(kw, f2, 0x05060708, {Tag::makeStr(TAG_FILENAME, QStringLiteral("no size"))}, now, &load));
    QCOMPARE(ix.keywordEntries(), 2);
    QList<SearchResEntry> r = ix.keywordResults(kw, QByteArray(), 0, 300, now);
    QCOMPARE(r.size(), 2);
    const quint32 info = quint32(kadTagInt(r[0].tags, TAG_PUBLISHINFO));
    QCOMPARE((info >> 16) & 0xFF, 1u);         // one publisher
    QCOMPARE(info & 0xFFFF, 1000u);             // trust 10.0 (only entry of its /24)
    // restrictive search: "desktop" and size > 500
    Writer tree;
    tree.u8(0).u8(0).u8(1).str16(QStringLiteral("desktop")).u8(3).u32(500).u8(1).u16(1).u8(TAG_FILESIZE);
    r = ix.keywordResults(kw, tree.data(), 0, 300, now);
    QCOMPARE(r.size(), 1);
    QCOMPARE(r[0].answer, f1);
    // sources
    QVERIFY(ix.addSource(f1, KadId::random(), 0x01020304, 4672, {Tag::makeInt(TAG_SOURCETYPE, 1), Tag::makeInt(TAG_SOURCEPORT, 4662)}, now, &load));
    QVERIFY(!ix.addSource(f1, KadId::random(), 0x01020305, 4672, {Tag::makeInt(TAG_SOURCEPORT, 4662)}, now, &load));   // no type
    r = ix.sourceResults(f1, 0, 0, 300, now);
    QCOMPARE(r.size(), 1);
    QCOMPARE(kadTagInt(r[0].tags, TAG_SOURCEIP), quint64(0x01020304));
    QCOMPARE(kadTagInt(r[0].tags, TAG_SOURCEUPORT), quint64(4672));
    // expiry
    ix.clean(now + 25 * 3600);
    QCOMPARE(ix.keywordEntries(), 0);
    QCOMPARE(ix.sourceEntries(), 0);
    // limits: full index still answers (load 100) but stores nothing more
    KadIndexLimits lim;
    lim.maxPerKeyword = 3;
    KadIndex small(lim);
    for (int i = 0; i < 6; ++i)
        small.addKeyword(kw, KadId::random(), quint32(i + 1), {Tag::makeStr(TAG_FILENAME, QStringLiteral("f")), Tag::makeInt(TAG_FILESIZE, 1)}, now, &load);
    QCOMPARE(small.keywordEntries(), 3);
    QCOMPARE(load, quint8(100));
}

void TstKad::fuzzParsers()
{
    QRandomGenerator rng(4242);
    const KadId a = KadId::random();
    KadPeer p = peerAt(0x01020304, a);
    QList<QByteArray> seeds;
    { HelloMsg h; h.id = a; h.version = 9; h.hasMisc = true; seeds << encodeHello(h); }
    { BootstrapRes r; r.id = a; r.contacts = {p, p}; seeds << encodeBootstrapRes(r); }
    { KadRes r; r.target = a; r.contacts = {p}; seeds << encodeKadRes(r); }
    { SearchRes r; r.sender = a; r.target = a; r.results.append({a, {Tag::makeStr(TAG_FILENAME, QStringLiteral("x")), Tag::makeInt(TAG_FILESIZE, 7)}}); seeds << encodeSearchRes(r); }
    { PublishKeyReq q; q.keyword = a; q.entries.append({a, {Tag::makeStr(TAG_FILENAME, QStringLiteral("n"))}}); seeds << encodePublishKeyReq(q); }
    { Writer w; w.u32(0).u32(2).u32(1); writePeer(w, p); w.u32(1).u32(2).u8(1); seeds << w.take(); }
    seeds << QByteArray::fromHex("000001040061626364") << QByteArray::fromHex("0000010300616263030a0000000101000002");
    int ok = 0;
    for (int it = 0; it < 30000; ++it) {
        QByteArray in = seeds[it % seeds.size()];
        const int mode = int(rng.bounded(4));
        if (mode == 0 && !in.isEmpty()) in.truncate(int(rng.bounded(in.size())));
        else if (mode == 1) { for (int k = 0; k < 4 && !in.isEmpty(); ++k) in[int(rng.bounded(in.size()))] = char(rng.bounded(256)); }
        else if (mode == 2) { in.resize(int(rng.bounded(300))); for (auto &c : in) c = char(rng.bounded(256)); }
        else in += QByteArray(int(rng.bounded(20)), char(rng.bounded(256)));
        { HelloMsg x; ok += decodeHello(in, &x); }
        { BootstrapRes x; ok += decodeBootstrapRes(in, &x); }
        { KadReq x; ok += decodeKadReq(in, &x); }
        { KadRes x; ok += decodeKadRes(in, &x); }
        { SearchKeyReq x; ok += decodeSearchKeyReq(in, &x); }
        { SearchSourceReq x; ok += decodeSearchSourceReq(in, &x); }
        { SearchRes x; ok += decodeSearchRes(in, &x); }
        { PublishKeyReq x; ok += decodePublishKeyReq(in, &x); }
        { PublishSourceReq x; ok += decodePublishSourceReq(in, &x); }
        { PublishRes x; ok += decodePublishRes(in, &x); }
        { Firewalled2Req x; ok += decodeFirewalled2Req(in, &x); }
        { FindBuddyReq x; ok += decodeFindBuddyReq(in, &x); }
        { FindBuddyRes x; ok += decodeFindBuddyRes(in, &x); }
        { CallbackReq x; ok += decodeCallbackReq(in, &x); }
        { FirewallUdpMsg x; ok += decodeFirewallUdp(in, &x); }
        { NodesDat x; ok += parseNodesDat(in, &x); }
        { quint8 op; QByteArray pl; ok += kadUnframe(in, &op, &pl); }
        { bool v; KadIndex::treeMatches(in, QStringLiteral("a b c"), {}, &v); }
        { Reader r(in); TagList t; ok += readKadTagList(r, &t); }
    }
    QVERIFY(ok > 0);
}

// ---------------------------------------------------------------- simulated network
namespace {
struct SimNet;
struct SimNode : KadHost {
    SimNet *net = nullptr;
    quint32 ip = 0;          // eD2k order
    quint16 port = 4672;
    QByteArray uh;
    QTemporaryDir dir;
    std::unique_ptr<KadNode> node;
    qint64 kadNowMs() const override;
    qint64 kadNowSecs() const override;
    void kadSendDatagram(quint32 ed2kIp, quint16 p, const QByteArray &bytes) override;
    QByteArray kadUserHash() const override { return uh; }
    quint16 kadTcpPort() const override { return 4662; }
    quint16 kadUdpPort() const override { return port; }
    quint8 kadCryptOptions() const override { return 3; }
    // [iss-17] buddies: a helper that offers itself (eD2k side accepts at once), a node that records the offers it took
    bool offerBuddy = false, takeBuddy = false;
    QList<QPair<quint32, quint16>> buddyRequests;   // eD2k IP, UDP port
    bool kadIncomingBuddy(quint32, quint16, const QByteArray &) override { return offerBuddy; }
    // [kad-2] a TCP firewall check asked of this node (it answers FIREWALLED_RES when the hook says it connects)
    std::function<bool(quint32 ed2kIp)> tcpCheck;
    bool kadTcpFirewallCheck(quint32 ed2kIp, quint16, const QByteArray &, quint8) override { return tcpCheck && tcpCheck(ed2kIp); }
    // [share-kad] as the plugin: one buddy connect at a time (another offer is refused while `connecting`)
    bool oneConnectAtATime = false, connecting = false;
    bool kadRequestBuddy(quint32 ed2kIp, quint16, quint16 udpPort, const QByteArray &, quint8) override
    {
        if (!takeBuddy || (oneConnectAtATime && connecting)) return false;
        connecting = true;
        buddyRequests.append({ed2kIp, udpPort});
        return true;
    }
};
struct SimNet {
    qint64 nowMs = 0;
    struct Msg { quint32 fromIp; quint16 fromPort; quint32 toIp; quint16 toPort; QByteArray data; };
    QList<Msg> queue;
    QHash<quint64, SimNode *> byAddr;
    quint64 delivered = 0, obfuscated = 0;
    QHash<quint32, QMap<qint64, int>> reqPerMinute;   // [kad-2] KADEMLIA2_REQ received: node IP -> minute -> count
    QSet<quint32> offline;                            // [kad-2] nodes whose datagrams are lost (both ways)
    QHash<quint64, QMap<qint64, int>> reqFromTo;     // [kad-3] KADEMLIA2_REQ: (from IP << 32 | to IP) -> minute -> count
    QHash<quint32, int> searchKeyFrom;                // [search-1] KADEMLIA2_SEARCH_KEY_REQ sent: node IP -> count
    // [share-kad] every datagram delivered while recordSent: when, from, to, opcode, its size on the wire, its target
    // (the first 16 payload bytes: the keyword or file of a PUBLISH request, the buddy ID of a FINDBUDDY_REQ)
    struct Sent { qint64 ms; quint32 from, to; quint8 op; int wire; KadId target; };
    QList<Sent> sent;
    bool recordSent = false;
    void record(const Msg &m, const QByteArray &plain)
    {
        if (!recordSent || plain.size() < 2) return;
        quint8 op = 0;
        QByteArray payload;   // a packed one unpacked
        if (!kadUnframe(plain, &op, &payload)) return;
        sent.append({nowMs, m.fromIp, m.toIp, op, int(m.data.size()), payload.size() >= 16 ? KadId::fromWire(payload.left(16)) : KadId()});
    }
    void countReq(quint32 fromIp, quint32 toIp, const QByteArray &plain)
    {
        if (plain.size() >= 2 && quint8(plain[1]) == KADEMLIA2_SEARCH_KEY_REQ) ++searchKeyFrom[fromIp];
        if (plain.size() < 2 || quint8(plain[1]) != KADEMLIA2_REQ) return;
        ++reqPerMinute[toIp][nowMs / 60000];
        ++reqFromTo[(quint64(fromIp) << 32) | toIp][nowMs / 60000];
    }
    // the most KADEMLIA2_REQ one node got from `fromIp` in one minute, minutes [from, to)
    int maxReqFrom(quint32 fromIp, qint64 from, qint64 to) const
    {
        int worst = 0;
        for (auto it = reqFromTo.begin(); it != reqFromTo.end(); ++it) {
            if (quint32(it.key() >> 32) != fromIp) continue;
            for (auto m = it.value().begin(); m != it.value().end(); ++m)
                if (m.key() >= from && m.key() < to) worst = qMax(worst, m.value());
        }
        return worst;
    }
    void deliver()
    {
        int guard = 0;
        while (!queue.isEmpty() && ++guard < 2000000) {
            const Msg m = queue.takeFirst();
            SimNode *n = byAddr.value((quint64(m.toIp) << 16) | m.toPort);
            if (!n || !n->node->running() || m.data.size() < 2) continue;
            if (offline.contains(m.fromIp) || offline.contains(m.toIp)) continue;
            ++delivered;
            const quint8 b0 = quint8(m.data[0]);
            if (b0 == PROT_KAD || b0 == PROT_KADPACK) {
                countReq(m.fromIp, m.toIp, m.data);
                record(m, m.data);
                n->node->handleDatagram(m.fromIp, m.fromPort, m.data, false, false, 0);
                continue;
            }
            const Deobfuscated d = n->node->deobfuscate(m.fromIp, m.data);
            if (!d.obfuscated || !d.kad) continue;
            ++obfuscated;
            countReq(m.fromIp, m.toIp, d.plain);
            record(m, d.plain);
            const bool valid = d.receiverVerifyKey && d.receiverVerifyKey == n->node->verifyKeyFor(m.fromIp);
            n->node->handleDatagram(m.fromIp, m.fromPort, d.plain, true, valid, d.senderVerifyKey);
        }
    }
    void run(int seconds, const std::function<bool()> &until = {})
    {
        for (int s = 0; s < seconds; ++s) {
            for (int k = 0; k < 10; ++k) { nowMs += 100; deliver(); }
            for (SimNode *n : std::as_const(byAddr)) n->node->tick();
            deliver();
            if (until && until()) return;
        }
    }
};
qint64 SimNode::kadNowMs() const { return net->nowMs; }
qint64 SimNode::kadNowSecs() const { return 1700000000 + net->nowMs / 1000; }
void SimNode::kadSendDatagram(quint32 ed2kIp, quint16 p, const QByteArray &bytes) { net->queue.append({ip, port, ed2kIp, p, bytes}); }
} // namespace

void TstKad::simulatedNetwork()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    const int N = 200;
    for (int i = 0; i < N; ++i) {
        auto n = std::make_unique<SimNode>();
        n->net = &net;
        n->ip = ipFromString(QStringLiteral("20.%1.%2.1").arg(i / 200).arg(i % 200));   // one /24 per node
        n->uh = md4(QByteArray("user") + QByteArray::number(i));
        // deterministic KadIDs: preferencesKad.dat written before the node loads it
        {
            QFile f(QDir(n->dir.path()).filePath(QStringLiteral("preferencesKad.dat")));
            QVERIFY(f.open(QIODevice::WriteOnly));
            Writer w; w.u32(0).u16(0).bytes(KadId::fromHash(md4(QByteArray("node") + QByteArray::number(i))).toWire()).u8(0);
            f.write(w.data());
        }
        KadConfig cfg;
        cfg.dataDir = n->dir.path();
        cfg.firewallChecks = false;
        cfg.maxPacketsPerSec = 200;
        cfg.searchTolerance = 0xFFFFFFFFu;   // 200 nodes: often nobody shares the target's first 8 bits
        n->node = std::make_unique<KadNode>(n.get(), cfg);
        net.byAddr.insert((quint64(n->ip) << 16) | n->port, n.get());
        nodes.push_back(std::move(n));
    }
    QCOMPARE(nodes[3]->node->id(), KadId::fromHash(md4("node3")));
    for (auto &n : nodes) n->node->start();
    const quint32 seed = kadIpFromEd2k(nodes[0]->ip);
    for (int i = 1; i < N; ++i) nodes[size_t(i)]->node->addBootstrapNode(seed, 4672, true);
    net.run(240);
    int minC = 1 << 30, sum = 0, conn = 0;
    for (auto &n : nodes) { minC = qMin(minC, n->node->contacts()); sum += n->node->contacts(); conn += n->node->connected(); }
    qInfo("simulated: %d nodes, avg %d contacts (min %d), %d connected, %llu datagrams (%llu obfuscated) in 240 virtual s",
          N, sum / N, minC, conn, net.delivered, net.obfuscated);
    QCOMPARE(conn, N);
    QVERIFY2(minC >= 10, qPrintable(QString::number(minC)));
    QVERIFY(sum / N >= 40);
    QVERIFY(net.obfuscated > net.delivered / 2);   // Kad v9 talks obfuscated
    // no two contacts with the same IP in any table
    for (auto &n : nodes) {
        QSet<quint32> ips;
        for (const Contact *c : n->node->routing()->all()) { QVERIFY(!ips.contains(c->ip)); ips.insert(c->ip); }
    }
    // node 7 shares a file: keyword + source publishing
    mx::SharedFile f;
    f.name = QStringLiteral("Simulated Kademlia Testfile.bin");
    f.size = 12345678;
    f.hashes.ed2k = md4("the simulated file");
    nodes[7]->node->setSharedFiles({f});
    net.run(400, [&] { return nodes[7]->node->counters().keywordsPublished >= 3 && nodes[7]->node->counters().filesPublished >= 1; });
    net.run(30);   // let the last store lookup reach all of its nodes
    const KadCounters &c7 = nodes[7]->node->counters();
    qInfo("publish: %llu keyword lookups and %llu file lookups answered (%llu/%llu PUBLISH_RES)", c7.keywordsPublished, c7.filesPublished,
          c7.keywordPublishes, c7.sourcePublishes);
    QVERIFY(c7.keywordsPublished >= 3);
    QVERIFY(c7.filesPublished >= 1);
    // the keyword is stored on nodes close to its hash
    const KadId target = kadKeywordHash(QStringLiteral("kademlia"));
    std::multimap<KadId, int> byDist;
    for (int i = 0; i < N; ++i) byDist.emplace(nodes[size_t(i)]->node->id() ^ target, i);
    int closeStored = 0, k = 0;
    for (auto it = byDist.begin(); it != byDist.end() && k < 10; ++it, ++k)
        if (!nodes[size_t(it->second)]->node->index().keywordResults(target, QByteArray(), 0, 10, net.nowMs / 1000 + 1700000000).isEmpty()) ++closeStored;
    qInfo("keyword \"kademlia\" stored on %d of the 10 closest nodes", closeStored);
    for (const char *w : {"simulated", "kademlia", "testfile"}) {
        const KadId t = kadKeywordHash(QString::fromLatin1(w));
        std::multimap<KadId, int> d;
        for (int i = 0; i < N; ++i) d.emplace(nodes[size_t(i)]->node->id() ^ t, i);
        int rank = 0, inTop = 0, total = 0;
        QStringList ranks;
        for (auto it = d.begin(); it != d.end(); ++it, ++rank) {
            if (nodes[size_t(it->second)]->node->index().keywordEntries() == 0) continue;
            if (nodes[size_t(it->second)]->node->index().keywordResults(t, QByteArray(), 0, 1, net.nowMs / 1000 + 1700000000).isEmpty()) continue;
            ++total;
            if (rank < 10) ++inTop;
            ranks << QString::number(rank);
        }
        qInfo("  %s: stored on %d nodes, %d of them among the 10 closest; distance ranks %s", w, total, inTop, qPrintable(ranks.join(QLatin1Char(','))));
    }
    QVERIFY(closeStored >= 6);
    // keyword search from another node
    QList<mx::SearchHit> hits;
    bool done = false;
    KadNode *searcher = nodes[150]->node.get();
    connect(searcher, &KadNode::searchHits, this, [&](quint32 id, const QList<mx::SearchHit> &h) { if (id == 77) hits << h; });
    connect(searcher, &KadNode::searchDone, this, [&](quint32 id) { if (id == 77) done = true; });
    mx::SearchQuery q;
    q.id = 77;
    q.text = QStringLiteral("kademlia testfile");
    int incoming = 0;   // [engine-3] answered keyword requests are reported for the SPM figure
    for (auto &n : nodes) connect(n->node.get(), &KadNode::incomingSearches, this, [&](int c) { incoming += c; });
    QVERIFY(searcher->search(q));
    net.run(60, [&] { return done; });
    QVERIFY(done);
    QCOMPARE(hits.size(), 1);
    qInfo("incoming keyword searches reported by the network: %d", incoming);
    QVERIFY(incoming >= 1);
    QCOMPARE(hits[0].hashes.ed2k, f.hashes.ed2k);
    QCOMPARE(hits[0].size, f.size);
    QCOMPARE(hits[0].sources[0].net, mx::Net::Kad);
    // [search-1] NetworkPlugin::searchFull as soon as the search started: its keyword lookup asks no further node (no
    // KADEMLIA2_SEARCH_KEY_REQ goes out) and the search ends; the same search from another node asks and finds
    {
        SimNode *fullNode = nodes[151].get(), *otherNode = nodes[152].get();
        int fullHits = 0, otherHits = 0;
        bool fullDone = false, otherDone = false;
        connect(fullNode->node.get(), &KadNode::searchHits, this, [&](quint32 id, const QList<mx::SearchHit> &h) { if (id == 78) fullHits += int(h.size()); });
        connect(fullNode->node.get(), &KadNode::searchDone, this, [&](quint32 id) { if (id == 78) fullDone = true; });
        connect(otherNode->node.get(), &KadNode::searchHits, this, [&](quint32 id, const QList<mx::SearchHit> &h) { if (id == 79) otherHits += int(h.size()); });
        connect(otherNode->node.get(), &KadNode::searchDone, this, [&](quint32 id) { if (id == 79) otherDone = true; });
        const int fullAsked = net.searchKeyFrom.value(fullNode->ip), otherAsked = net.searchKeyFrom.value(otherNode->ip);
        q.id = 78;
        QVERIFY(fullNode->node->search(q));
        fullNode->node->searchFull(q.id);
        q.id = 79;
        QVERIFY(otherNode->node->search(q));
        net.run(90, [&] { return fullDone && otherDone; });
        qInfo("searchFull: %d keyword requests, %d results, done %d; the same search without it: %d keyword requests, %d results",
              net.searchKeyFrom.value(fullNode->ip) - fullAsked, fullHits, fullDone, net.searchKeyFrom.value(otherNode->ip) - otherAsked,
              otherHits);
        QCOMPARE(net.searchKeyFrom.value(fullNode->ip), fullAsked);
        QVERIFY(fullDone);
        QVERIFY(net.searchKeyFrom.value(otherNode->ip) > otherAsked);
        QCOMPARE(otherHits, 1);
        QVERIFY(otherDone);
    }
    // source search from a third node
    QList<KadSource> srcs;
    KadNode *dl = nodes[120]->node.get();
    connect(dl, &KadNode::sourcesFound, this, [&](const QString &, const QByteArray &, const QList<KadSource> &s) { srcs << s; });
    dl->findSources(QStringLiteral("dl1"), f.hashes.ed2k, f.size, f.name);
    net.run(60, [&] { return !srcs.isEmpty(); });
    QCOMPARE(srcs.size(), 1);
    QCOMPARE(srcs[0].userHash, nodes[7]->uh);
    QCOMPARE(srcs[0].ip, nodes[7]->ip);
    QCOMPARE(srcs[0].type, quint8(1));
    // hostile datagrams do not hurt
    QRandomGenerator rng(7);
    const quint64 before = nodes[9]->node->counters().droppedMalformed + nodes[9]->node->counters().droppedUnsolicited;
    for (int i = 0; i < 5000; ++i) {
        QByteArray d;
        d.append(char(PROT_KAD)).append(char(rng.bounded(256)));
        QByteArray pl(int(rng.bounded(120)), '\0');
        for (auto &c : pl) c = char(rng.bounded(256));
        nodes[9]->node->handleDatagram(ipFromString(QStringLiteral("33.1.%1.2").arg(i % 250)), 4672, d + pl, false, false, 0);
    }
    net.deliver();
    QVERIFY(nodes[9]->node->counters().droppedMalformed + nodes[9]->node->counters().droppedUnsolicited > before);
    QVERIFY(nodes[9]->node->running());
    // nodes.dat persistence round trip
    QVERIFY(nodes[11]->node->saveNodesDat());
    QFile nf(QDir(nodes[11]->dir.path()).filePath(QStringLiteral("nodes.dat")));
    QVERIFY(nf.open(QIODevice::ReadOnly));
    NodesDat nd;
    QVERIFY(parseNodesDat(nf.readAll(), &nd));
    QCOMPARE(nd.entries.size(), nodes[11]->node->contacts());
}

// ---------------------------------------------------------------- loopback plugin instances
namespace {
struct KadInstance {
    mxtest::MemSettings settings;
    mxtest::FileLibrary lib;
    mxtest::NullLimiter limiter;
    QTemporaryDir dir;
    std::shared_ptr<Ed2kCore> core = makeSharedCore();
    std::unique_ptr<KadPlugin> kad;
    // lanTcp false: the eD2k side takes no LAN or loopback address as a source, so this node checks nobody's TCP port
    explicit KadInstance(bool firewalled = false, bool udpFirewalled = false, int findBuddyDelay = 5, bool checks = false,
                         bool lanTcp = true)
    {
        settings.setValue(QStringLiteral("ed2k/tcpPort"), 0);
        settings.setValue(QStringLiteral("ed2k/udpPort"), 0);
        settings.setValue(QStringLiteral("ed2k/allowLan"), lanTcp);
        settings.setValue(QStringLiteral("ed2k/autoConnect"), false);
        settings.setValue(QStringLiteral("ed2k/autoUpdateServerList"), false);
        settings.setValue(QStringLiteral("ed2k/udpPing"), false);
        settings.setValue(QStringLiteral("kad/allowLan"), true);
        settings.setValue(QStringLiteral("kad/allowSameIp"), true);
        settings.setValue(QStringLiteral("kad/firewallChecks"), checks);
        settings.setValue(QStringLiteral("kad/autoBootstrap"), false);
        settings.setValue(QStringLiteral("kad/forceFirewalled"), firewalled);
        settings.setValue(QStringLiteral("kad/forceUdpFirewalled"), udpFirewalled);
        settings.setValue(QStringLiteral("kad/findBuddyDelay"), findBuddyDelay);
        kad = std::make_unique<KadPlugin>(core);
        mx::PluginContext ctx = mxtest::makeContext(&settings, &lib, &limiter, dir.path());
        ctx.dataDir = QDir(dir.path()).filePath(QStringLiteral("kad"));
        kad->init(ctx);
        kad->start();
    }
    ~KadInstance() { kad->stop(); }
    quint16 udp() const { return core->udpLocalPort(); }
};

bool waitUntil(const std::function<bool()> &f, int ms)
{
    QElapsedTimer t; t.start();
    while (!f()) {
        if (t.elapsed() > ms) return false;
        QTest::qWait(100);
    }
    return true;
}

QString makeRandomFile(const QString &path, qint64 size)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return QString();
    QRandomGenerator rng{quint32(size)};
    QByteArray buf(1 << 20, '\0');
    while (f.size() < size) {
        for (auto &c : buf) c = char(rng.bounded(256));
        f.write(buf.left(int(qMin<qint64>(buf.size(), size - f.size()))));
    }
    return path;
}
} // namespace

// [iss-17] a node firewalled for TCP whose UDP firewall test finds no usable tester: every lookup of the test runs out of
// candidates with no check running, and the next one starts at once. The test's clock is set once (aMule:
// UDPFirewallTester.cpp ReCheckFirewallUDP / Connected), so 6 minutes after the first lookup the node gives up ("timed
// out, assuming UDP firewalled"), searches a buddy and, with one, publishes its sources. Before, every new lookup set
// the clock again and the node waited for ever (interop-1, a real aMule with two contacts: more than 12 minutes)
void TstKad::udpTestTimesOutWithoutTester()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    const int N = 13, FW = N - 1;
    KadConfig fwCfg;
    for (int i = 0; i < N; ++i) {
        auto n = std::make_unique<SimNode>();
        n->net = &net;
        n->ip = ipFromString(QStringLiteral("20.17.%1.1").arg(i));
        n->uh = md4(QByteArray("iss17 user") + QByteArray::number(i));
        KadConfig cfg;
        cfg.dataDir = n->dir.path();
        cfg.maxPacketsPerSec = 200;
        cfg.searchTolerance = 0xFFFFFFFFu;
        if (i == FW) {
            cfg.firewallChecks = true;     // TCP: nobody connects back (the host makes no connection); UDP: no tester
            cfg.findBuddyDelaySecs = 30;
            n->takeBuddy = true;
            fwCfg = cfg;
        } else {
            cfg.firewallChecks = false;    // open helpers: they offer themselves as buddies
            n->offerBuddy = true;
        }
        n->node = std::make_unique<KadNode>(n.get(), cfg);
        net.byAddr.insert((quint64(n->ip) << 16) | n->port, n.get());
        nodes.push_back(std::move(n));
    }
    for (auto &n : nodes) n->node->start();
    const quint32 seed = kadIpFromEd2k(nodes[0]->ip);
    for (int i = 1; i < N; ++i) nodes[size_t(i)]->node->addBootstrapNode(seed, 4672, true);
    net.run(120);
    // the firewalled node starts again from its nodes.dat (as in interop-1: "2 contacts from nodes.dat"): the first
    // lookup of its UDP test has every helper to ask, so it ends after the external port is known (two PONGs, about
    // 15 s) and with no candidate left: the case where the next lookup started the clock again
    SimNode *fwHost = nodes[size_t(FW)].get();
    fwHost->node->stop();
    fwHost->node = std::make_unique<KadNode>(fwHost, fwCfg);
    KadNode *fw = fwHost->node.get();
    QStringList log;
    qint64 timedOutAt = 0, buddySearchAt = 0;
    connect(fw, &KadNode::logMessage, this, [&](const QString &line) {
        log << line;
        if (line.contains(QLatin1String("UDP firewall test timed out")) && !timedOutAt) timedOutAt = net.nowMs / 1000;
        if (line.contains(QLatin1String("firewalled, looking for a buddy")) && !buddySearchAt) buddySearchAt = net.nowMs / 1000;
    });
    fw->start();
    QVERIFY2(fw->contacts() >= N - 2, qPrintable(QString::number(fw->contacts())));
    mx::SharedFile f;
    f.name = QStringLiteral("OctoMX Kad Firewalled Sample.bin");
    f.size = 4567890;
    f.hashes.ed2k = md4("the iss-17 file");
    fw->setSharedFiles({f});
    net.run(60, [&] { return fw->connected(); });
    QVERIFY(fw->connected());
    const qint64 connectedAt = net.nowMs / 1000;   // the UDP test's first lookup starts in this tick
    QVERIFY(fw->firewalled());
    // the first five minutes: the test is still running (no tester, no answer), nothing waits for its verdict yet
    net.run(300);
    QVERIFY2(!timedOutAt, qPrintable(log.join(QLatin1Char('\n'))));
    QVERIFY(!fw->udpFirewalled() && !fw->firewallInfo().udpTimedOut && fw->firewallInfo().udpFinished == 0);
    QVERIFY(!buddySearchAt && !fw->hasBuddy() && fw->publishWaitsForBuddy());
    QCOMPARE(fw->counters().filesPublished, quint64(0));
    // after 6 minutes: the timeout, then the buddy search
    net.run(120, [&] { return timedOutAt && buddySearchAt; });
    qInfo("connected at %lld s, UDP test timed out at %lld s, buddy search at %lld s (virtual)", connectedAt, timedOutAt, buddySearchAt);
    QVERIFY2(timedOutAt, "the UDP firewall test never timed out: its clock was set again by every lookup");
    QVERIFY2(timedOutAt - connectedAt > 6 * 60 && timedOutAt - connectedAt <= 6 * 60 + 5, qPrintable(QString::number(timedOutAt - connectedAt)));
    QVERIFY(fw->udpFirewalled() && fw->firewallInfo().udpTimedOut);
    QVERIFY(buddySearchAt >= timedOutAt);
    // a helper offers itself: taken, and the sources go out with it
    net.run(100, [&] { return !fwHost->buddyRequests.isEmpty(); });
    QVERIFY2(!fwHost->buddyRequests.isEmpty(), qPrintable(log.join(QLatin1Char('\n'))));
    fw->buddyConnected(fwHost->buddyRequests.first().first, fwHost->buddyRequests.first().second);
    QVERIFY(fw->hasBuddy() && !fw->publishWaitsForBuddy());
    net.run(300, [&] { return fw->counters().filesPublished >= 1 && fw->publishedFileCount() == 1; });
    QVERIFY2(fw->counters().filesPublished >= 1, qPrintable(log.join(QLatin1Char('\n'))));
    QCOMPARE(fw->publishedFileCount(), 1);
    int stored = 0;
    for (int i = 0; i < FW; ++i) stored += nodes[size_t(i)]->node->index().sourceEntries();
    QVERIFY(stored > 0);

    // [kad-4] the verdict the Connection Test shows (KadPlugin::diagnostics): this test's, "timed out" ...
    using V = KadNode::FirewallInfo::Udp;
    QCOMPARE(fw->firewallInfo().udpVerdict, V::TimedOut);
    QVERIFY(!fw->firewallInfo().udpVerdictIsOld);
    // ... and when a new test runs (Test Now calls recheckFirewall; a reporter's report, 24 s after it, said "running
    // (0 of 2)", Unknown) it is still the last one's, marked as such, until the new test has its own
    fw->recheckFirewall();
    net.run(2);
    QCOMPARE(fw->firewallInfo().udpFinished, 0);
    QVERIFY(!fw->firewallInfo().udpTimedOut);
    QCOMPARE(fw->firewallInfo().udpVerdict, V::TimedOut);
    QVERIFY(fw->firewallInfo().udpVerdictIsOld);
    net.run(7 * 60, [&] { return fw->firewallInfo().udpTimedOut; });
    QCOMPARE(fw->firewallInfo().udpVerdict, V::TimedOut);
    QVERIFY(!fw->firewallInfo().udpVerdictIsOld);
}

namespace {
// [kad-2] a simulated network of `helpers` open nodes (no checks of their own) and one node that runs the firewall
// checks; the helpers answer its TCP check requests (FIREWALLED_RES) through `tcpCheck`
struct CheckNet {
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    QStringList log;
    SimNode *checker = nullptr;
    explicit CheckNet(int helpers, bool checksOnChecker, int firstOctet = 21)
    {
        for (int i = 0; i <= helpers; ++i) {
            auto n = std::make_unique<SimNode>();
            n->net = &net;
            n->ip = ipFromString(QStringLiteral("%1.17.%2.1").arg(firstOctet).arg(i));
            n->uh = md4(QByteArray("kad-2 user") + QByteArray::number(i));
            KadConfig cfg;
            cfg.dataDir = n->dir.path();
            cfg.maxPacketsPerSec = 200;
            cfg.searchTolerance = 0xFFFFFFFFu;
            cfg.firewallChecks = i == helpers && checksOnChecker;
            n->node = std::make_unique<KadNode>(n.get(), cfg);
            net.byAddr.insert((quint64(n->ip) << 16) | n->port, n.get());
            nodes.push_back(std::move(n));
        }
        checker = nodes.back().get();
        QObject::connect(checker->node.get(), &KadNode::logMessage, [this](const QString &l) { log << l; });
    }
    void start()
    {
        for (auto &n : nodes) n->node->start();
        const quint32 seed = kadIpFromEd2k(nodes[0]->ip);
        for (size_t i = 1; i < nodes.size(); ++i) nodes[i]->node->addBootstrapNode(seed, 4672, true);
    }
};
} // namespace

// [kad-2] the TCP firewall check counts an ACK only when the tester sent it on a connection it opened to us. aMule and
// eMule send it on a connection that already exists between the two, also one WE opened (both sides check each other
// at the start: we connect to the tester for its check, it answers ours on that connection): that proves nothing
// about our port. interop-1 runF4: an OctoMX whose incoming TCP was blocked said "we are open".
void TstKad::tcpAckOnOurConnectionNotCounted()
{
    // inbound blocked: no tester can open a connection to the checker; two of them have one the checker opened and
    // send their ACK there (one before its FIREWALLED_RES arrives, one after)
    {
        CheckNet c(12, true);
        KadNode *fw = c.checker->node.get();
        const quint32 fwEd2k = c.checker->ip;
        int asked = 0;
        QList<quint32> later;   // testers whose ACK comes after their answer
        for (size_t i = 0; i + 1 < c.nodes.size(); ++i) {
            SimNode *h = c.nodes[i].get();
            h->tcpCheck = [&, h](quint32 ed2kIp) {
                if (ed2kIp != fwEd2k) return false;
                ++asked;
                if (asked == 1) fw->onTcpFirewallAck(h->ip, false);   // before its FIREWALLED_RES
                else if (asked == 2) later << h->ip;
                return true;   // "connected": FIREWALLED_RES goes out
            };
        }
        c.start();
        c.net.run(900, [&] {
            for (quint32 ip : std::as_const(later)) fw->onTcpFirewallAck(ip, false);
            later.clear();
            return fw->firewallKnown();
        });
        const QString all = c.log.join(QLatin1Char('\n'));
        QVERIFY2(fw->firewallKnown(), qPrintable(all));
        QVERIFY2(fw->firewalled(), qPrintable(all));
        QVERIFY2(!all.contains(QLatin1String("we are open")), qPrintable(all));
        QCOMPARE(fw->firewallInfo().tcpAcks, 0);
        QCOMPARE(int(c.log.filter(QStringLiteral("came on a connection we opened")).size()), 2);
        QVERIFY2(asked >= 6, qPrintable(QString::number(asked)));   // the two were replaced by two more testers
        QVERIFY(fw->firewallInfo().tcpAnswers >= 4);   // the asks go out before the answers come: sometimes more
    }
    // an open node: the testers connect to it and send the ACK there
    {
        CheckNet c(12, true, 22);
        KadNode *fw = c.checker->node.get();
        const quint32 fwEd2k = c.checker->ip;
        QList<quint32> acks;
        quint32 counted = 0;
        for (size_t i = 0; i + 1 < c.nodes.size(); ++i) {
            SimNode *h = c.nodes[i].get();
            h->tcpCheck = [&, h](quint32 ed2kIp) {
                if (ed2kIp != fwEd2k) return false;
                acks << h->ip;
                return true;
            };
        }
        c.start();
        c.net.run(120, [&] {
            for (quint32 ip : std::as_const(acks)) {
                fw->onTcpFirewallAck(ip, true);
                if (!counted && fw->firewallInfo().tcpAcks == 1) counted = ip;
            }
            acks.clear();
            return fw->firewallKnown() && !fw->firewalled();
        });
        QVERIFY2(fw->firewallKnown() && !fw->firewalled(), qPrintable(c.log.join(QLatin1Char('\n'))));
        QVERIFY(c.log.join(QLatin1Char('\n')).contains(QLatin1String("TCP firewall check passed, we are open")));
        QVERIFY(fw->firewallInfo().tcpAcks >= 2);
        // one ACK per tester: the same one again counts for nothing, nor does a later one on our own connection
        const int acksNow = fw->firewallInfo().tcpAcks, answersNow = fw->firewallInfo().tcpAnswers;
        QVERIFY(counted);
        fw->onTcpFirewallAck(counted, true);
        fw->onTcpFirewallAck(counted, false);
        QCOMPARE(fw->firewallInfo().tcpAcks, acksNow);
        QCOMPARE(fw->firewallInfo().tcpAnswers, answersNow);
    }
}

// [kad-2] a network that has no more contacts to give (three nodes): the random lookup (every 10 s below 30 contacts)
// and the self lookup (every 60 s) back off. After the first minutes one node gets far fewer than the 10 KADEMLIA2_REQ
// per minute from one address that aMule accepts (PacketTracking.cpp:128-130); a node joining later is found again
// at once. A start in a big network is not slower (the lookups of its first five minutes: printed)
void TstKad::sparseNetworkLookupsBackOff()
{
    CheckNet c(2, false, 23);
    c.start();
    c.net.run(10 * 60);
    for (auto &n : c.nodes) QCOMPARE(n->node->contacts(), 2);
    const quint32 watched = c.nodes[0]->ip;
    const qint64 from = c.net.nowMs / 60000;
    c.net.run(30 * 60);
    int worst = 0, total = 0;
    const QMap<qint64, int> &perMinute = c.net.reqPerMinute.value(watched);
    for (auto it = perMinute.begin(); it != perMinute.end(); ++it) {
        if (it.key() < from) continue;
        worst = qMax(worst, it.value());
        total += it.value();
    }
    int early = 0;
    for (auto it = perMinute.begin(); it != perMinute.end(); ++it)
        if (it.key() < 2) early = qMax(early, it.value());
    qInfo("3 nodes: KADEMLIA2_REQ to one node, minutes 10-40: at most %d per minute, %d in all (first 2 minutes: at most %d per minute)",
          worst, total, early);
    QVERIFY2(worst <= 3, qPrintable(QString::number(worst)));
    // a fourth node joins: the others take it into their tables and come back to the short intervals
    auto n = std::make_unique<SimNode>();
    n->net = &c.net;
    n->ip = ipFromString(QStringLiteral("23.17.9.1"));
    n->uh = md4("kad-2 late user");
    KadConfig cfg;
    cfg.dataDir = n->dir.path();
    cfg.maxPacketsPerSec = 200;
    cfg.searchTolerance = 0xFFFFFFFFu;
    cfg.firewallChecks = false;
    n->node = std::make_unique<KadNode>(n.get(), cfg);
    c.net.byAddr.insert((quint64(n->ip) << 16) | n->port, n.get());
    n->node->start();
    n->node->addBootstrapNode(kadIpFromEd2k(watched), 4672, true);
    c.nodes.push_back(std::move(n));
    c.net.run(120, [&] { for (auto &x : c.nodes) if (x->node->contacts() < 3) return false; return true; });
    for (auto &x : c.nodes) QCOMPARE(x->node->contacts(), 3);

    // a big network: the first five minutes of 200 nodes, lookups and contacts
    SimNet big;
    std::vector<std::unique_ptr<SimNode>> bn;
    for (int i = 0; i < 200; ++i) {
        auto b = std::make_unique<SimNode>();
        b->net = &big;
        b->ip = ipFromString(QStringLiteral("24.%1.%2.1").arg(i / 200).arg(i % 200));
        b->uh = md4(QByteArray("kad-2 big") + QByteArray::number(i));
        KadConfig bc;
        bc.dataDir = b->dir.path();
        bc.firewallChecks = false;
        bc.maxPacketsPerSec = 200;
        bc.searchTolerance = 0xFFFFFFFFu;
        b->node = std::make_unique<KadNode>(b.get(), bc);
        big.byAddr.insert((quint64(b->ip) << 16) | b->port, b.get());
        bn.push_back(std::move(b));
    }
    for (auto &b : bn) b->node->start();
    for (size_t i = 1; i < bn.size(); ++i) bn[i]->node->addBootstrapNode(kadIpFromEd2k(bn[0]->ip), 4672, true);
    big.run(300);
    quint64 lookups = 0;
    int minC = 1 << 30, sum = 0, conn = 0;
    for (auto &b : bn) {
        lookups += b->node->counters().lookups;
        minC = qMin(minC, b->node->contacts());
        sum += b->node->contacts();
        conn += b->node->connected();
    }
    qInfo("200 nodes, first 300 s: %llu lookups (%.1f per node), avg %d contacts (min %d), %d connected", lookups,
          double(lookups) / 200, sum / 200, minC, conn);
    QCOMPARE(conn, 200);
    QVERIFY2(minC >= 10, qPrintable(QString::number(minC)));
}

// [kad-2] a node with a small table that was offline (a laptop, a router restart) for 40 minutes: its lookups backed
// off while nothing answered. When it is back its old contacts answer but none is new, and nobody unknown asks it
// (the others have backed off too): connected again, and the first answer after unanswered lookups, bring the short
// intervals back, so it finds the nodes that joined while it was away within minutes, not an hour
void TstKad::sparseLookupsAfterOffline()
{
    // outage minutes -> {seconds to X's first lookup, seconds until X has all 15 others}
    auto scenario = [](int outage, int firstOctet) -> QPair<qint64, qint64> {
        CheckNet c(7, false, firstOctet);
        SimNode *x = c.nodes.back().get();
        KadNode *xn = x->node.get();
        c.start();
        c.net.run(15 * 60);
        if (xn->contacts() != 7) return {-2, -2};
        c.net.offline.insert(x->ip);
        c.net.run((outage - 5) * 60);
        // eight nodes join while it is away
        for (int i = 0; i < 8; ++i) {
            auto n = std::make_unique<SimNode>();
            n->net = &c.net;
            n->ip = ipFromString(QStringLiteral("%1.18.%2.1").arg(firstOctet).arg(i));
            n->uh = md4(QByteArray("kad-2 joined") + QByteArray::number(i));
            KadConfig cfg;
            cfg.dataDir = n->dir.path();
            cfg.maxPacketsPerSec = 200;
            cfg.searchTolerance = 0xFFFFFFFFu;
            cfg.firewallChecks = false;
            n->node = std::make_unique<KadNode>(n.get(), cfg);
            c.net.byAddr.insert((quint64(n->ip) << 16) | n->port, n.get());
            n->node->start();
            n->node->addBootstrapNode(kadIpFromEd2k(c.nodes[0]->ip), 4672, true);
            c.nodes.push_back(std::move(n));
        }
        c.net.run(5 * 60);
        c.net.offline.remove(x->ip);
        const qint64 back = c.net.nowMs;
        const quint64 lookups0 = xn->counters().lookups;
        qint64 firstLookup = -1, found = -1;
        c.net.run(90 * 60, [&] {
            if (firstLookup < 0 && xn->counters().lookups > lookups0) firstLookup = (c.net.nowMs - back) / 1000;
            if (found < 0 && xn->contacts() >= 15) found = (c.net.nowMs - back) / 1000;
            return found >= 0;
        });
        return {firstLookup, found};
    };
    for (int outage : {40, 10}) {
        const auto r = scenario(outage, 25 + (outage == 10));
        qInfo("offline %d min while 8 nodes join, back: first lookup after %lld s, all 15 others in the table after %lld s",
              outage, r.first, r.second);
        QVERIFY2(r.second >= 0 && r.second <= 5 * 60, qPrintable(QString::number(r.second)));
    }
    // nobody joins: no new contact brings the short intervals back, the two rules do. The 3 nodes are offline from
    // minute `from` for `outage` minutes; counted: the lookups X starts in the 10 minutes after it is back
    auto quiet = [](int from, int outage, int firstOctet, quint64 *resets) -> quint64 {
        CheckNet c(2, false, firstOctet);
        SimNode *x = c.nodes.back().get();
        KadNode *xn = x->node.get();
        c.start();
        c.net.run(from * 60);
        c.net.offline.insert(x->ip);
        c.net.run(outage * 60);
        c.net.offline.remove(x->ip);
        const quint64 l0 = xn->counters().lookups, r0 = xn->counters().sparseResets;
        c.net.run(10 * 60);
        *resets = xn->counters().sparseResets - r0;
        return xn->counters().lookups - l0;
    };
    quint64 resets = 0;
    // 25 minutes away: more than the 20 without contact after which a node is not connected
    const quint64 afterLong = quiet(15, 25, 28, &resets);
    qInfo("3 nodes, X offline from minute 15 for 25 min: %llu lookups in the 10 min after, %llu resets", afterLong, resets);
    QVERIFY2(resets >= 1, "connected again: back to the short intervals");
    QVERIFY2(afterLong >= 6, qPrintable(QString::number(afterLong)));
    // 5 minutes away at minute 3, while the lookups still come often: some get no answer; still connected after
    const quint64 afterShort = quiet(3, 5, 29, &resets);
    qInfo("3 nodes, X offline from minute 3 for 5 min: %llu lookups in the 10 min after, %llu resets", afterShort, resets);
    QVERIFY2(resets >= 1, "the first answer after unanswered lookups: back to the short intervals");
}

// [kad-3] the lookup of the UDP firewall test (NodeFwCheckUdp) runs once per test, as in aMule and eMule
// (UDPFirewallTester.cpp: ReCheckFirewallUDP, Connected), also when it finds no tester; the verdict comes from the
// 6 minute timeout of 6548e6d. Before, it was started again every 18 to 45 s for the rest of the hour. Printed: the
// same in a network of 200 nodes
void TstKad::udpTestLookupOncePerTest()
{
    {
        CheckNet c(2, true, 31);   // nobody can test: the two others are in the table of X
        KadNode *xn = c.checker->node.get();
        const quint32 x = c.checker->ip;
        c.start();
        c.net.run(30 * 60);
        const int worst = c.net.maxReqFrom(x, 2, 30);
        qInfo("3 nodes, UDP test without a tester: %llu test lookup(s) in 30 min, %llu lookups in all, at most %d "
              "KADEMLIA2_REQ a minute from X to one node in minutes 2-30",
              xn->counters().udpTestLookups, xn->counters().lookups, worst);
        QVERIFY2(xn->udpFirewalled(), "the timeout gives the verdict");
        QCOMPARE(xn->counters().udpTestLookups, quint64(1));
        QVERIFY2(worst <= 3, qPrintable(QString::number(worst)));
        c.net.run(35 * 60);   // the hourly recheck: a new test, one more lookup
        QCOMPARE(xn->counters().udpTestLookups, quint64(2));
    }
    {
        CheckNet c(199, true, 32);   // the testers it finds refuse (the simulated eD2k side opens no connection)
        KadNode *xn = c.checker->node.get();
        const quint32 x = c.checker->ip;
        c.start();
        c.net.run(15 * 60);
        qInfo("200 nodes, UDP test without a tester: %llu test lookup(s) in 15 min, %llu lookups in all, at most %d "
              "KADEMLIA2_REQ a minute from X to one node in minutes 2-15, %d contacts, UDP firewalled %d",
              xn->counters().udpTestLookups, xn->counters().lookups, c.net.maxReqFrom(x, 2, 15), xn->contacts(),
              int(xn->udpFirewalled()));
        QVERIFY(xn->connected());
    }
}

void TstKad::loopbackPlugins_data()
{
    QTest::addColumn<int>("mode");   // 0 open source, 1 firewalled source (direct UDP callback), 2 firewalled source with buddy
    QTest::newRow("open-source") << 0;
    QTest::newRow("firewalled-direct-callback") << 1;
    QTest::newRow("firewalled-buddy") << 2;
    // [iss-11] H1: the same, with the sharer's eD2k connection table full (ed2k/maxConnections 10, 12 idle
    // incoming connections) and its connect queue full of sources that never answer: the Kad callback still
    // reaches the downloader at once
    QTest::newRow("firewalled-buddy-busy") << 3;
}

void TstKad::loopbackPlugins()
{
    QFETCH(int, mode);
    std::vector<std::unique_ptr<KadInstance>> inst;
    const int N = 6, SHARER = 2, GETTER = 5;
    for (int i = 0; i < N; ++i) inst.push_back(std::make_unique<KadInstance>(i == SHARER && mode >= 1, i == SHARER && mode >= 2));
    // mesh-ish bootstrap: everyone knows instance 0, instance 0 knows instance 1
    for (int i = 1; i < N; ++i) inst[size_t(i)]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[0]->udp()), QString());
    inst[0]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[1]->udp()), QString());
    QVERIFY(waitUntil([&] {
        for (auto &x : inst) if (x->kad->node()->contacts() < N - 2 || !x->kad->node()->connected()) return false;
        return true;
    }, 60000));
    KadNode *sharer = inst[SHARER]->kad->node();
    QStringList sharerLog;   // [share-kad]
    connect(inst[SHARER]->kad.get(), &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { sharerLog << l; });
    if (mode == 1) QVERIFY(sharer->directCallbackPossible());
    if (mode >= 2) {
        QVERIFY(waitUntil([&] { return sharer->hasBuddy(); }, 90000));
        qInfo("buddy found");
    }
    // instance SHARER shares a file
    const QString path = makeRandomFile(QDir(inst[SHARER]->dir.path()).filePath(QStringLiteral("OctoMX Kad Loopback Sample.bin")),
                                        2 * 9728000 + 4321);
    const mx::SharedFile sf = inst[SHARER]->lib.addFile(path);
    QVERIFY(sf.hashes.ed2k.size() == 16);
    inst[SHARER]->kad->setSharedFiles(inst[SHARER]->lib.sharedFiles());
    QVERIFY(!inst[SHARER]->kad->fileOffered(sf));   // [iss-15] #41 not before its source publish was acknowledged
    QVERIFY2(waitUntil([&] { return sharer->counters().keywordsPublished >= 2 && sharer->counters().filesPublished >= 1; }, 180000),
             qPrintable(sharer->statusText()));
    // [iss-11] the status line says how far the shared files are
    QCOMPARE(sharer->publishedFileCount(), 1);
    QVERIFY(inst[SHARER]->kad->fileOffered(sf));    // [iss-15] #41 published: the Network column lists Kad
    QVERIFY2(inst[SHARER]->kad->status().statusText.contains(QLatin1String(", 1 of 1 shared file published")),
             qPrintable(inst[SHARER]->kad->status().statusText));
    // keyword search
    KadPlugin *getter = inst[GETTER]->kad.get();
    QList<mx::SearchHit> hits;
    bool done = false;
    connect(getter, &mx::NetworkPlugin::searchHits, this, [&](quint32 id, const QList<mx::SearchHit> &h) { if (id == 9) hits << h; });
    connect(getter, &mx::NetworkPlugin::searchDone, this, [&](quint32 id) { if (id == 9) done = true; });
    mx::SearchQuery q;
    q.id = 9;
    q.text = QStringLiteral("loopback sample");
    getter->search(q);
    QVERIFY(waitUntil([&] { return done; }, 90000));
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits[0].hashes.ed2k, sf.hashes.ed2k);
    QCOMPARE(hits[0].size, sf.size);
    // source search → download through the eD2k RangeSource
    QList<mx::SearchSource> sources;
    connect(getter, &mx::NetworkPlugin::sourcesFound, this, [&](const QString &id, const QList<mx::SearchSource> &s) { if (id == QLatin1String("dl")) sources << s; });
    getter->findSources(QStringLiteral("dl"), hits[0].hashes, hits[0].size, hits[0].fileName);
    QVERIFY(waitUntil([&] { return !sources.isEmpty(); }, 90000));
    QCOMPARE(sources[0].net, mx::Net::Kad);
    qInfo("source: %s", qPrintable(sources[0].uri));
    if (mode == 1) QVERIFY(sources[0].uri.contains(QLatin1String("dcb=1")));
    if (mode >= 2) QVERIFY(sources[0].uri.contains(QLatin1String("bid=")));
    QTcpServer silent;   // [iss-11] H1: accepts (the kernel does) and never says a word
    QList<QTcpSocket *> idle;
    if (mode == 3) {
        Ed2kCore *sc = inst[SHARER]->core.get();
        inst[SHARER]->settings.setValue(QStringLiteral("ed2k/maxConnections"), 10);
        QVERIFY(silent.listen(QHostAddress::LocalHost));
        for (int i = 0; i < 30; ++i) {
            PeerDescriptor d;
            d.ip = ipFromString(QStringLiteral("127.0.0.1"));
            d.port = silent.serverPort();
            sc->connectPeer(d);
        }
        for (int i = 0; i < 12; ++i) {
            auto *s = new QTcpSocket(this);
            s->connectToHost(QHostAddress::LocalHost, sc->tcpPort());
            idle << s;
        }
        QVERIFY(waitUntil([&] { return sc->connectionCount() >= 10; }, 5000));
        qInfo("sharer busy: %d eD2k connections, limit 10", sc->connectionCount());
    }
    const QString out = QDir(inst[GETTER]->dir.path()).filePath(QStringLiteral("download.bin"));
    mxtest::SimpleDownloader dl(out, sf.size, sf.hashes.ed2k);
    mx::RangeSource *rs = getter->openSource(QStringLiteral("dl"), hits[0].hashes, hits[0].size, sources[0]);
    QVERIFY(rs);
    connect(getter, &mx::NetworkPlugin::hashSetLearned, this, [&](const QString &, const QString &, qint64, const QList<QByteArray> &h) { dl.setPartHashes(h); });
    connect(inst[GETTER]->core.get(), &Ed2kCore::hashSetLearned, this, [&](const QString &, const QString &, qint64, const QList<QByteArray> &h) { dl.setPartHashes(h); });
    dl.addSource(rs);
    QVERIFY2(waitUntil([&] { return dl.done(); }, 120000), qPrintable(dl.summary() + QLatin1Char(' ') + rs->stateText()));
    QVERIFY(dl.verifiedParts() >= 3);
    QFile a(path), b(out);
    QVERIFY(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
    QVERIFY(a.readAll() == b.readAll());
    qInfo("mode %d: downloaded %lld bytes via Kad-found source, byte-identical", mode, sf.size);
    rs->close();
    delete rs;   // before the engines go away
    qDeleteAll(idle);
    // [share-kad] the callback through the buddy: relayed by the buddy, taken and connected by the sharer, each said
    // (the file by its first 8 characters, no address) and counted
    if (mode >= 2) {
        quint64 relayed = 0;   // api
        for (auto &x : inst) relayed += x->kad->node()->counters().callbacksRelayed;   // api
        QVERIFY(relayed >= 1);   // api
        QVERIFY(sharer->counters().callbacksTaken >= 1 && sharer->counters().callbackConnects >= 1);   // api
        const QString cb = QStringLiteral("Kad callback via buddy (file %1): connected").arg(QString::fromLatin1(sf.hashes.ed2k.toHex().left(8)));
        QVERIFY2(sharerLog.join(QLatin1Char('\n')).contains(cb), qPrintable(sharerLog.join(QLatin1Char('\n'))));   // api
    }
    // [iss-11] M2: when the buddy goes, the source entries that named it are forgotten and the line says why
    if (mode >= 2) {
        QVERIFY(sharer->publishedFileCount() >= 1);
        sharer->buddyLost();
        QCOMPARE(sharer->publishedFileCount(), 0);
        QVERIFY2(inst[SHARER]->kad->status().statusText.contains(QLatin1String("not published yet: firewalled, looking for a buddy")),
                 qPrintable(inst[SHARER]->kad->status().statusText));
    }
}

// [iss-11] #39: firewalled (TCP and UDP), no buddy (none asked for during the test), no direct callback:
// nothing is published, neither keywords nor sources, as in eMule (SharedFileList::Publish), because
// nobody could reach us; the status line says why instead of "published 0".
void TstKad::firewalledWithoutBuddyPublishesNothing()
{
    std::vector<std::unique_ptr<KadInstance>> inst;
    const int N = 4, SHARER = 2;
    for (int i = 0; i < N; ++i) inst.push_back(std::make_unique<KadInstance>(i == SHARER, i == SHARER, i == SHARER ? 3600 : 5));
    for (int i = 1; i < N; ++i) inst[size_t(i)]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[0]->udp()), QString());
    inst[0]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[1]->udp()), QString());
    KadNode *sharer = inst[SHARER]->kad->node();
    QVERIFY(waitUntil([&] { return sharer->connected() && sharer->contacts() >= N - 2; }, 60000));
    QVERIFY(sharer->firewalled() && !sharer->hasBuddy() && !sharer->directCallbackPossible());
    const QString path = makeRandomFile(QDir(inst[SHARER]->dir.path()).filePath(QStringLiteral("OctoMX Kad Hidden Sample.bin")), 300000);
    const mx::SharedFile hiddenFile = inst[SHARER]->lib.addFile(path);
    QVERIFY(hiddenFile.hashes.ed2k.size() == 16);
    inst[SHARER]->kad->setSharedFiles(inst[SHARER]->lib.sharedFiles());
    QTest::qWait(8000);   // several publish rounds (one every second)
    QCOMPARE(sharer->counters().keywordsPublished, quint64(0));
    QCOMPARE(sharer->counters().filesPublished, quint64(0));
    QCOMPARE(sharer->publishedFileCount(), 0);
    QVERIFY(!inst[SHARER]->kad->fileOffered(hiddenFile));   // [iss-15] #41 connected, but not published
    QVERIFY(sharer->publishWaitsForBuddy());
    const QString st = inst[SHARER]->kad->status().statusText;
    // [iss-11] L-c no buddy search yet (the first one is an hour away here): it does not say "no buddy found"
    QVERIFY2(st.contains(QLatin1String("shared files not published yet: firewalled, looking for a buddy")), qPrintable(st));
    for (int i = 0; i < N; ++i)
        if (i != SHARER) QCOMPARE(inst[size_t(i)]->kad->node()->index().keywordEntries() + inst[size_t(i)]->kad->node()->index().sourceEntries(), 0);
}

// [kad-4] a callback through our buddy, asked by an aMule downloader. A firewalled source's entry names its buddy in
// TAG_BUDDYHASH; OctoMX writes it as eMule does, the hex of the buddy ID's wire bytes (Search.cpp: md4str(GetData())),
// and eMule reads it back so (md4cpy into GetDataPtr). aMule reads the same text as big-endian bytes (SetValueBE) and
// sends that ID in KADEMLIA_CALLBACK_REQ; the buddy relays it unchecked as OP_CALLBACK. Against the real aMule 2.3.3
// (closed network, kad-4) the callback came to OctoMX and was dropped: nobody could download from a firewalled OctoMX
// through its buddy from aMule. The loopback test (loopbackPlugins "firewalled-buddy") passed because its downloader is
// OctoMX, which reads the tag as it was written; this checks what each real client sends.
void TstKad::callbackFromAnAMuleDownloader()
{
    SimNet net;
    SimNode n;
    n.net = &net;
    n.ip = ipFromString(QStringLiteral("20.44.4.1"));
    n.uh = md4(QByteArray("kad-4 firewalled sharer"));
    KadConfig cfg;
    cfg.dataDir = n.dir.path();
    n.node = std::make_unique<KadNode>(&n, cfg);
    KadNode *k = n.node.get();
    mx::SharedFile f;
    f.name = QStringLiteral("kad4 callback sample.bin");
    f.size = 307200;
    f.hashes.ed2k = md4(QByteArray("kad-4 shared file"));
    k->setSharedFiles({f});
    const QByteArray fileWire = KadId::fromHash(f.hashes.ed2k).toWire();   // eMule and aMule: CUInt128(hash), WriteUInt128
    const QByteArray tag = QByteArray::fromHex(k->buddyHashTag().toLatin1());
    QCOMPARE(tag.size(), 16);
    QCOMPARE(tag, k->buddyId().toWire());
    const QByteArray fromEmule = tag;                              // md4cpy(GetDataPtr()), WriteUInt128: the same bytes
    const QByteArray fromAmule = KadId::fromHash(tag).toWire();    // SetValueBE(hash), WriteUInt128
    QVERIFY(fromAmule != fromEmule);
    QCOMPARE(fromAmule, k->buddyId().toHash());                    // as captured: c2679ff2... for the ID C2679FF2...
    QVERIFY(k->checkCallback(fromEmule, fileWire));
    QVERIFY2(k->checkCallback(fromAmule, fileWire), "an aMule downloader's callback is dropped");
    // still nothing for another ID or a file that is not shared
    QVERIFY(!k->checkCallback(KadId::fromHash(md4(QByteArray("another node"))).toWire(), fileWire));
    QVERIFY(!k->checkCallback(fromAmule, KadId::fromHash(md4(QByteArray("not shared"))).toWire()));
    QVERIFY(!k->checkCallback(fromEmule, f.hashes.ed2k.left(15) + 'x'));
}

// [iss-11] L-c every node firewalled for TCP: nobody offers itself as a buddy. Before the search ends the line says it is
// looking; after a search that ended without one it says plainly that nobody can reach us
void TstKad::buddySearchWithoutOffer()
{
    std::vector<std::unique_ptr<KadInstance>> inst;
    const int N = 4, SHARER = 2;
    // all firewalled for TCP (none offers itself as a buddy), the others open for UDP (they are contacts)
    for (int i = 0; i < N; ++i) inst.push_back(std::make_unique<KadInstance>(true, i == SHARER, i == SHARER ? 8 : 3600));
    for (int i = 1; i < N; ++i) inst[size_t(i)]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[0]->udp()), QString());
    inst[0]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[1]->udp()), QString());
    KadNode *sharer = inst[SHARER]->kad->node();
    const QString path = makeRandomFile(QDir(inst[SHARER]->dir.path()).filePath(QStringLiteral("OctoMX Kad Lonely Sample.bin")), 200000);
    QVERIFY(inst[SHARER]->lib.addFile(path).hashes.ed2k.size() == 16);
    inst[SHARER]->kad->setSharedFiles(inst[SHARER]->lib.sharedFiles());
    QVERIFY(waitUntil([&] { return sharer->connected() && sharer->contacts() >= N - 2; }, 60000));
    if (!sharer->buddySearchFailed())
        QVERIFY2(inst[SHARER]->kad->status().statusText.contains(QLatin1String("not published yet: firewalled, looking for a buddy")),
                 qPrintable(inst[SHARER]->kad->status().statusText));
    QVERIFY2(waitUntil([&] { return sharer->buddySearchFailed(); }, 90000), qPrintable(inst[SHARER]->kad->status().statusText));
    QVERIFY(!sharer->hasBuddy());
    QVERIFY2(inst[SHARER]->kad->status().statusText.contains(
                 QLatin1String("shared files not published: firewalled, no buddy found (nobody can reach you through Kad)")),
             qPrintable(inst[SHARER]->kad->status().statusText));

    // a node that checks for itself: until the check has a verdict the line says it is checking, never "no buddy"
    KadInstance checker(false, false, 3600, true);
    checker.kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[0]->udp()), QString());
    const QString p2 = makeRandomFile(QDir(checker.dir.path()).filePath(QStringLiteral("OctoMX Kad Checker Sample.bin")), 100000);
    QVERIFY(checker.lib.addFile(p2).hashes.ed2k.size() == 16);
    checker.kad->setSharedFiles(checker.lib.sharedFiles());
    KadNode *cn = checker.kad->node();
    int checkingSeen = 0;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 15000 && !(cn->connected() && cn->firewallKnown())) {
        const QString st = checker.kad->status().statusText;
        if (cn->connected() && !cn->firewallKnown() && cn->firewalled()) {
            QVERIFY2(st.contains(QLatin1String("shared files not published yet: checking whether others can reach you")), qPrintable(st));
            ++checkingSeen;
        }
        QVERIFY2(!st.contains(QLatin1String("no buddy found")) && !st.contains(QLatin1String("looking for a buddy")), qPrintable(st));
        QTest::qWait(20);
    }
    qInfo("the checking line seen %d times before the verdict", checkingSeen);
    QVERIFY(checkingSeen > 0);
    // [iss-11] G-2 the eD2k test support sets MX_LOOPBACK_ONLY=1: the Kad line says so
    QVERIFY(mx::netpolicy::loopbackOnly());
    QVERIFY2(checker.kad->status().statusText.contains(QLatin1String("restricted to this computer (MX_LOOPBACK_ONLY)")),
             qPrintable(checker.kad->status().statusText));
}

// [kad-2] the real plugins over TCP. B checks A as OctoMX does (it opens a connection to A and sends the ACK there):
// counted. C cannot check (it takes no loopback source); it answers A's request with an ACK on the connection A
// opened to it, as aMule does when a connection exists: not counted, and the log says why
void TstKad::tcpAckConnectionDirection()
{
    {
        KadInstance b;
        KadInstance a(false, false, 3600, true);   // runs the firewall checks
        a.kad->addServer(QStringLiteral("127.0.0.1:%1").arg(b.udp()), QString());
        KadNode *an = a.kad->node();
        QStringList log;
        connect(an, &KadNode::logMessage, this, [&log](const QString &l) { log << l; });
        QVERIFY2(waitUntil([&] { return an->firewallInfo().tcpAcks == 1; }, 30000), qPrintable(log.join(QLatin1Char('\n'))));
        QVERIFY(log.filter(QStringLiteral("came on a connection we opened")).isEmpty());
    }
    KadInstance c(false, false, 5, false, false);
    KadInstance a(false, false, 3600, true);
    a.kad->addServer(QStringLiteral("127.0.0.1:%1").arg(c.udp()), QString());
    KadNode *an = a.kad->node();
    QStringList log;
    connect(an, &KadNode::logMessage, this, [&log](const QString &l) { log << l; });
    QVERIFY2(waitUntil([&] { return an->connected(); }, 30000), qPrintable(log.join(QLatin1Char('\n'))));
    QTest::qWait(1000);   // A's FIREWALLED2_REQ (sent with its HELLO) has reached C
    bool sent = false;
    connect(c.core.get(), &Ed2kCore::peerHandshake, this, [&sent](PeerConnection *pc) {
        if (pc->outgoing() || sent) return;
        sent = true;
        pc->send(PROT_EMULE, OP_KAD_FWTCPCHECK_ACK);   // on the connection A opened
    });
    PeerDescriptor d;
    d.ip = ipFromString(QStringLiteral("127.0.0.1"));
    d.port = c.core->tcpPort();
    QVERIFY(a.core->connectPeerNow(d, Ed2kCore::Asker::Own, "kad-2 test"));
    QVERIFY2(waitUntil([&] { return !log.filter(QStringLiteral("came on a connection we opened")).isEmpty(); }, 15000),
             qPrintable(log.join(QLatin1Char('\n'))));
    QVERIFY(sent);
    QCOMPARE(an->firewallInfo().tcpAcks, 0);
}

void TstKad::udpReask()
{
    // two eD2k engines on loopback: B is queued at A (1 slot taken by C) and re-asks over UDP
    // (OP_REASKFILEPING → OP_REASKACK with the queue rank). Kad marks both as reachable.
    KadInstance a, b, c;
    for (KadInstance *x : {&b, &c}) x->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(a.udp()), QString());
    a.kad->addServer(QStringLiteral("127.0.0.1:%1").arg(b.udp()), QString());
    QVERIFY(waitUntil([&] { return a.kad->node()->connected() && b.kad->node()->connected() && c.kad->node()->connected(); }, 30000));
    a.settings.setValue(QStringLiteral("ed2k/uploadSlots"), 1);
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("reask.bin")), 3 * 9728000);
    const mx::SharedFile sf = a.lib.addFile(path);
    a.core->setSharedFiles(a.lib.sharedFiles());
    auto src = [&](KadInstance &x) {
        mx::SearchSource s;
        s.net = mx::Net::Kad;
        s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=3").arg(a.core->tcpPort()).arg(toHex(a.core->userHash()));
        return x.kad->openSource(QStringLiteral("r"), sf.hashes, sf.size, s);
    };
    // C takes the only slot and keeps it (never requests data → slot held until idle timeout)
    mx::RangeSource *rc = src(c);
    rc->open();
    QVERIFY(waitUntil([&] { return rc->state() == mx::RangeSource::Ready; }, 20000));
    // B gets queued
    auto *rb = static_cast<Ed2kRangeSource *>(src(b));
    rb->open();
    QVERIFY(waitUntil([&] { return rb->state() == mx::RangeSource::Queued && rb->queueRank() == 1; }, 20000));
    // the 29-minute timer would fire much later: trigger the UDP re-ask directly
    const int answeredBefore = a.core->uploads()->udpReasksAnswered();
    QCOMPARE(rb->udpReasks(), 0);
    QVERIFY(rb->debugForceReask());
    QVERIFY(waitUntil([&] { return a.core->uploads()->udpReasksAnswered() > answeredBefore; }, 10000));
    QVERIFY(waitUntil([&] { return !rb->udpPending(); }, 10000));
    QCOMPARE(rb->udpReasks(), 1);
    QCOMPARE(rb->queueRank(), 1);
    qInfo("UDP re-ask answered: rank %d", rb->queueRank());
    rb->close(); rc->close();
    delete rb;
    delete rc;
}

namespace {
// A library that exposes one running download: only the verified parts can be read.
class PartialLibrary : public mx::LibraryAccess {
public:
    QString path;
    mx::SharedFile file;
    QSet<int> verified;
    QList<mx::SharedFile> sharedFiles() const override { return {}; }
    bool findByHash(const mx::FileHashes &h, mx::SharedFile *out) const override
    {
        if (h.ed2k != file.hashes.ed2k) return false;
        if (out) *out = file;
        return true;
    }
    QByteArray read(const mx::FileHashes &h, qint64 off, qint64 len) override
    {
        if (h.ed2k != file.hashes.ed2k || off < 0 || len <= 0) return {};
        for (qint64 p = off / 9728000; p <= (off + len - 1) / 9728000; ++p) if (!verified.contains(int(p))) return {};
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly) || !f.seek(off)) return {};
        return f.read(len);
    }
    QList<QByteArray> ed2kPartHashes(const mx::FileHashes &) const override { return {}; }
};
} // namespace

void TstKad::partialFileSharing()
{
    QTemporaryDir dir;
    const QString path = makeRandomFile(dir.filePath(QStringLiteral("partial.bin")), 3 * 9728000 + 1000);
    bool okHash = false;
    const mxtest::Ed2kFileHash eh = mxtest::hashFile(path, &okHash);
    QVERIFY(okHash);
    PartialLibrary plib;
    plib.path = path;
    plib.file.path = path;
    plib.file.name = QStringLiteral("partial.bin");
    plib.file.size = QFileInfo(path).size();
    plib.file.hashes.ed2k = eh.fileHash;
    plib.verified = {0, 2};
    // A: downloading the file (has parts 0 and 2), serves them
    mxtest::MemSettings sa, sb;
    mxtest::NullLimiter la, lb;
    mxtest::FileLibrary libB;
    for (mxtest::MemSettings *s : {&sa, &sb}) {
        s->setValue(QStringLiteral("ed2k/tcpPort"), 0);
        s->setValue(QStringLiteral("ed2k/udpPort"), 0);
        s->setValue(QStringLiteral("ed2k/allowLan"), true);
        s->setValue(QStringLiteral("ed2k/autoConnect"), false);
        s->setValue(QStringLiteral("ed2k/autoUpdateServerList"), false);
        s->setValue(QStringLiteral("ed2k/udpPing"), false);
    }
    Ed2kPlugin a, b;
    a.init(mxtest::makeContext(&sa, &plib, &la, dir.filePath(QStringLiteral("a"))));
    b.init(mxtest::makeContext(&sb, &libB, &lb, dir.filePath(QStringLiteral("b"))));
    a.start();
    b.start();
    a.core()->ensureDownload(QStringLiteral("running"), plib.file.hashes, plib.file.size, plib.file.name);
    a.core()->learnHashset(eh.fileHash, eh.parts);
    QVERIFY(a.core()->isPartialFile(eh.fileHash));
    QCOMPARE(a.core()->availableParts(eh.fileHash, plib.file.size), (QList<bool>{true, false, true, false}));
    QCOMPARE(a.core()->partStatus(eh.fileHash, plib.file.size).toHex(), QByteArray("040005"));   // 4 parts, bits 0 and 2
    // B downloads part 0 from A
    mx::SearchSource s;
    s.net = mx::Net::ED2K;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=3").arg(a.core()->tcpPort()).arg(toHex(a.core()->userHash()));
    mx::RangeSource *rs = b.openSource(QStringLiteral("d"), plib.file.hashes, plib.file.size, s);
    QVERIFY(rs);
    mxtest::SimpleDownloader dl(dir.filePath(QStringLiteral("out.bin")), plib.file.size, eh.fileHash);
    dl.setWanted(0, 9728000);
    connect(&b, &mx::NetworkPlugin::hashSetLearned, this, [&](const QString &, const QString &, qint64, const QList<QByteArray> &h) { dl.setPartHashes(h); });
    dl.addSource(rs);
    QVERIFY2(waitUntil([&] { return dl.done(); }, 60000), qPrintable(dl.summary() + QLatin1Char(' ') + rs->stateText()));
    QCOMPARE(dl.verifiedParts(), 1);
    // the peer saw only the verified parts
    const auto av = rs->available();
    QCOMPARE(av.size(), 2);
    QCOMPARE(av[0], (QPair<qint64, qint64>(0, 9728000)));
    QCOMPARE(av[1], (QPair<qint64, qint64>(2 * 9728000, 3 * 9728000)));
    qInfo("partial file: peer saw parts 0 and 2, part 0 downloaded and verified");
    rs->close();
    delete rs;
    b.stop();
    a.stop();
}

// ================================================================ [share-kad] buddy and publishing
// Lines marked "// api" use what share-kad added; tools for the baseline run of the unchanged program remove them (and
// the blocks between "// api-begin" and "// api-end").
namespace {
// a node of a simulated network with a chosen Kad ID (preferencesKad.dat written before the node reads it)
SimNode *addSimNode(SimNet &net, std::vector<std::unique_ptr<SimNode>> &nodes, const QString &ip, const KadId &id, KadConfig cfg)
{
    auto n = std::make_unique<SimNode>();
    n->net = &net;
    n->ip = ipFromString(ip);
    n->uh = md4(ip.toLatin1() + QByteArray(" share-kad user"));
    QFile f(QDir(n->dir.path()).filePath(QStringLiteral("preferencesKad.dat")));
    if (f.open(QIODevice::WriteOnly)) {
        Writer w;
        w.u32(0).u16(0).bytes(id.toWire()).u8(0);
        f.write(w.data());
        f.close();
    }
    cfg.dataDir = n->dir.path();
    n->node = std::make_unique<KadNode>(n.get(), cfg);
    net.byAddr.insert((quint64(n->ip) << 16) | n->port, n.get());
    nodes.push_back(std::move(n));
    return nodes.back().get();
}

// an ID whose first 8 bits (the search tolerance) are `region`
KadId idInRegion(quint8 region, const QByteArray &seed)
{
    const KadId h = KadId::fromHash(md4(seed));
    return KadId((quint32(region) << 24) | (h.chunk(0) & 0xFFFFFFu), h.chunk(1), h.chunk(2), h.chunk(3));
}

quint8 regionOf(const KadId &id) { return quint8(id.chunk(0) >> 24); }

// lan: the nodes have LAN addresses and run in LAN mode, as eMule without the flood limits (a small network sends far
// more to each node than a large one: the tests of the publish state, not of the limits)
KadConfig helperConfig(bool wideTolerance, bool lan = false)
{
    KadConfig c;
    c.firewallChecks = false;
    c.maxPacketsPerSec = 400;
    c.allowLan = lan;
    if (wideTolerance) c.searchTolerance = 0xFFFFFFFFu;
    return c;
}

KadConfig firewalledConfig(bool wideTolerance, bool lan = false)
{
    KadConfig c = helperConfig(wideTolerance, lan);
    c.forceTcpFirewalled = true;
    c.forceUdpFirewalled = true;
    return c;
}

// start all, bootstrap from node 0; true when every node is connected within `secs` virtual seconds
bool bootSim(SimNet &net, std::vector<std::unique_ptr<SimNode>> &nodes, int secs = 300)
{
    for (auto &n : nodes) n->node->start();
    const quint32 seed = kadIpFromEd2k(nodes[0]->ip);
    for (size_t i = 1; i < nodes.size(); ++i) nodes[i]->node->addBootstrapNode(seed, 4672, true);
    net.run(secs, [&] {
        for (auto &n : nodes) if (!n->node->connected()) return false;
        return true;
    });
    for (auto &n : nodes) if (!n->node->connected()) return false;
    return true;
}

SimNode *nodeAt(SimNet &net, quint32 ed2kIp) { return net.byAddr.value((quint64(ed2kIp) << 16) | 4672); }

// the most datagrams of `op` from `from` that one node got within any 60 s
int worstPerMinute(const SimNet &net, quint32 from, quint8 op, const KadId &target = KadId(), bool anyTarget = true)
{
    QHash<quint32, QList<qint64>> at;
    for (const SimNet::Sent &s : net.sent)
        if (s.from == from && s.op == op && (anyTarget || s.target == target)) at[s.to].append(s.ms);
    int worst = 0;
    for (const QList<qint64> &l : std::as_const(at))
        for (int i = 0; i < l.size(); ++i) {
            int n = 0;
            for (int j = i; j < l.size() && l[j] - l[i] < 60000; ++j) ++n;
            worst = qMax(worst, n);
        }
    return worst;
}

mx::SharedFile sampleFile(const QString &name, int i)
{
    mx::SharedFile f;
    f.name = name;
    f.size = 700000000 + qint64(i) * 4099;
    f.hashes.ed2k = md4(QByteArray("share-kad file ") + name.toUtf8() + QByteArray::number(i));
    return f;
}
} // namespace

// Item 1. The reporters (issues 39, 44): behind CGNAT, "buddy searches 191, offers 1", never a buddy. eMule looks for a
// buddy only around its own ID inverted (Kademlia.cpp, ~KadID) and so did OctoMX; an ID persists, so a region where no
// node offers itself stays such for good. Here the 30 nodes of that region do not offer themselves (firewalled
// themselves, serving another node ...), 60 nodes elsewhere do. The first search is eMule's; the ones after it go to
// other regions, and a node there becomes the buddy. A receiver does not check how near the asker is (eMule
// KademliaUDPListener.cpp Process_KADEMLIA_FINDBUDDY_REQ, aMule the same): it checks only that it is open and has no
// buddy, and echoes the BuddyID field, which stays our ID inverted (the ID the buddy keeps for us and downloaders name).
void TstKad::buddySearchOtherTargets()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    const KadId fwId = KadId::fromHash(md4(QByteArray("share-kad firewalled node")));
    const quint8 inverted = regionOf(fwId ^ KadId::allOnes());
    for (int i = 0; i < 30; ++i)
        addSimNode(net, nodes, QStringLiteral("20.31.%1.1").arg(i), idInRegion(inverted, "near " + QByteArray::number(i)), helperConfig(false));
    for (int i = 0; i < 60; ++i) {
        KadId id = KadId::fromHash(md4("far " + QByteArray::number(i)));
        if (regionOf(id) == inverted) id = idInRegion(quint8(inverted + 1), "far " + QByteArray::number(i));
        addSimNode(net, nodes, QStringLiteral("20.32.%1.1").arg(i), id, helperConfig(false))->offerBuddy = true;
    }
    KadConfig fwCfg = firewalledConfig(false);
    fwCfg.findBuddyDelaySecs = 60;
    SimNode *fwHost = addSimNode(net, nodes, QStringLiteral("20.30.0.1"), fwId, fwCfg);
    fwHost->takeBuddy = true;
    KadNode *fw = fwHost->node.get();
    QStringList log;
    connect(fw, &KadNode::logMessage, this, [&](const QString &l) { log << QStringLiteral("%1 s: %2").arg(net.nowMs / 1000).arg(l); });
    QCOMPARE(fw->id(), fwId);
    QVERIFY(bootSim(net, nodes));
    QVERIFY(fw->firewalled() && fw->udpFirewalled());
    net.recordSent = true;
    const qint64 t0 = net.nowMs;
    net.run(2 * 3600, [&] { return !fwHost->buddyRequests.isEmpty(); });
    const qint64 tookMin = (net.nowMs - t0) / 60000;
    qInfo("first buddy connect after %lld virtual min", tookMin);
    QVERIFY2(!fwHost->buddyRequests.isEmpty(), qPrintable(QStringLiteral("no buddy offer in 2 h; the log:\n") + log.join(QLatin1Char('\n'))));
    QVERIFY2(tookMin <= 25, qPrintable(log.join(QLatin1Char('\n'))));
    // every FINDBUDDY_REQ carries our ID inverted; the first search asked only the region of that ID (eMule's search)
    QList<SimNet::Sent> reqs;
    for (const SimNet::Sent &s : net.sent) if (s.from == fwHost->ip && s.op == KADEMLIA_FINDBUDDY_REQ) reqs << s;
    QVERIFY(!reqs.isEmpty());
    for (const SimNet::Sent &s : reqs) QCOMPARE(s.target, fwId ^ KadId::allOnes());
    QCOMPARE(regionOf(nodeAt(net, reqs.first().to)->node->id()), inverted);
    // the buddy is a node of another region, found by a later search
    const SimNode *buddy = nodeAt(net, fwHost->buddyRequests.first().first);
    QVERIFY(buddy && regionOf(buddy->node->id()) != inverted);
    QVERIFY2(log.join(QLatin1Char('\n')).contains(QLatin1String("looking for a buddy (search 2, in another region")), qPrintable(log.join(QLatin1Char('\n'))));   // api
    QCOMPARE(fw->counters().buddyRequests, quint64(reqs.size()));   // api
    QVERIFY(fw->counters().buddySearches >= 2 && fw->counters().buddySearches < fw->counters().buddyRequests);   // api
    // with the buddy: no more searches
    fw->buddyConnected(fwHost->buddyRequests.first().first, fwHost->buddyRequests.first().second);
    QVERIFY(fw->hasBuddy());
    const int before = int(reqs.size());
    net.run(40 * 60);
    int after = 0;
    for (const SimNet::Sent &s : net.sent) if (s.from == fwHost->ip && s.op == KADEMLIA_FINDBUDDY_REQ) ++after;
    QCOMPARE(after, before);
    // the buddy goes: a search at once (6.01: 30 s later), its first FINDBUDDY_REQ some seconds after the lookup starts
    const qint64 lost = net.nowMs;
    fw->buddyLost();
    net.run(60, [&] {
        for (const SimNet::Sent &s : net.sent) if (s.from == fwHost->ip && s.op == KADEMLIA_FINDBUDDY_REQ && s.ms >= lost) return true;
        return false;
    });
    qint64 firstAfter = -1;
    for (const SimNet::Sent &s : net.sent)
        if (s.from == fwHost->ip && s.op == KADEMLIA_FINDBUDDY_REQ && s.ms >= lost) { firstAfter = s.ms - lost; break; }
    qInfo("buddy lost: the first request %lld ms later", firstAfter);
    QVERIFY2(firstAfter >= 0 && firstAfter <= 10000, qPrintable(QString::number(firstAfter)));   // the lookup asks after its first answers
    QVERIFY(fw->counters().buddiesFound == 1 && fw->counters().buddiesLost == 1);   // api
}

// Item 1, the pace: nobody offers. A search every 10 min, each in a region not asked in this series, at most 66
// requests in any hour (eMule: 3 searches of at most 11), no node asked twice within 20 min, never more than eMule's
// receivers take from one address (FINDBUDDY_REQ: 2 a minute, PacketTracking.cpp)
void TstKad::buddySearchPaceAndCap()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    // 8 regions of 15 nodes each: a search there has more than 11 nodes to ask
    for (int i = 0; i < 120; ++i)
        addSimNode(net, nodes, QStringLiteral("20.33.%1.1").arg(i), idInRegion(quint8(0x10 + 0x1F * (i % 8)), "pace " + QByteArray::number(i)), helperConfig(false));
    KadConfig fwCfg = firewalledConfig(false);
    fwCfg.findBuddyDelaySecs = 30;
    SimNode *fwHost = addSimNode(net, nodes, QStringLiteral("20.30.1.1"), KadId::fromHash(md4(QByteArray("pace firewalled"))), fwCfg);
    fwHost->takeBuddy = true;
    KadNode *fw = fwHost->node.get();
    int searches = 0;
    QString lastDone;   // the log and the Connection Test's Buddy row give the same totals (6.01: the row read 0)
    connect(fw, &KadNode::logMessage, this, [&](const QString &l) {
        if (l.startsWith(QLatin1String("firewalled, looking for a buddy"))) ++searches;
        if (l.startsWith(QLatin1String("buddy search ")) && l.contains(QLatin1String(" done: "))) lastDone = l;
    });
    QVERIFY(bootSim(net, nodes));
    net.recordSent = true;
    net.run(3 * 3600);
    QList<SimNet::Sent> reqs;
    for (const SimNet::Sent &s : net.sent) if (s.from == fwHost->ip && s.op == KADEMLIA_FINDBUDDY_REQ) reqs << s;
    int worstHour = 0, worstGapMin = 1 << 30;
    QHash<quint32, qint64> last;
    QSet<quint32> asked;
    for (int i = 0; i < reqs.size(); ++i) {
        int n = 0;
        for (int j = i; j < reqs.size() && reqs[j].ms - reqs[i].ms < 3600 * 1000; ++j) ++n;
        worstHour = qMax(worstHour, n);
        if (last.contains(reqs[i].to)) worstGapMin = qMin<int>(worstGapMin, int((reqs[i].ms - last[reqs[i].to]) / 60000));
        last[reqs[i].to] = reqs[i].ms;
        asked.insert(reqs[i].to);
    }
    qInfo("3 virtual h, nobody offers: %d searches, %d requests to %d nodes, at most %d in an hour, the same node again after %d min at least",
          searches, int(reqs.size()), int(asked.size()), worstHour, worstGapMin == (1 << 30) ? -1 : worstGapMin);
    QVERIFY2(searches >= 15 && searches <= 19, qPrintable(QString::number(searches)));   // one each 10 min
    QVERIFY(worstHour <= 66);
    QVERIFY(worstGapMin >= 20);
    QVERIFY(worstPerMinute(net, fwHost->ip, KADEMLIA_FINDBUDDY_REQ) <= 2);
    QVERIFY(asked.size() > 30);   // more than one region's nodes
    QCOMPARE(fw->counters().buddySearches, quint64(searches));   // api
    QCOMPARE(fw->counters().buddyRequests, quint64(reqs.size()));   // api
    QVERIFY(fw->buddySearchFailed() && !fw->hasBuddy());
    qInfo("the last line: %s", qPrintable(lastDone));
    QVERIFY2(lastDone.endsWith(QStringLiteral("(since start: %1 searches, %2 requests, 0 offers)").arg(searches).arg(reqs.size())), qPrintable(lastDone));
}

// Item 1, a connect that fails. Several nodes offer themselves in one search; the plugin makes one connection at a time.
// Before: the offers that came while the first connect ran were refused at once and forgotten; when that connect failed
// (refused, timed out, closed before the handshake) nothing was said and the next try came with the next search, 20 min
// later. Now the offers wait, a failure is said and counted, and the next one is tried at once
void TstKad::buddyConnectFailedTriesNext()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    const KadId fwId = KadId::fromHash(md4(QByteArray("share-kad connect fails")));
    const quint8 inverted = regionOf(fwId ^ KadId::allOnes());
    for (int i = 0; i < 6; ++i)
        addSimNode(net, nodes, QStringLiteral("20.34.%1.1").arg(i), idInRegion(inverted, "offer " + QByteArray::number(i)), helperConfig(false))->offerBuddy = true;
    for (int i = 0; i < 30; ++i)
        addSimNode(net, nodes, QStringLiteral("20.35.%1.1").arg(i), KadId::fromHash(md4("other " + QByteArray::number(i))), helperConfig(false));
    KadConfig fwCfg = firewalledConfig(false);
    fwCfg.findBuddyDelaySecs = 30;
    SimNode *fwHost = addSimNode(net, nodes, QStringLiteral("20.30.2.1"), fwId, fwCfg);
    fwHost->takeBuddy = true;
    fwHost->oneConnectAtATime = true;
    KadNode *fw = fwHost->node.get();
    QStringList log;
    connect(fw, &KadNode::logMessage, this, [&](const QString &l) { log << QStringLiteral("%1 s: %2").arg(net.nowMs / 1000).arg(l); });
    QVERIFY(bootSim(net, nodes));
    net.run(600, [&] { return !fwHost->buddyRequests.isEmpty(); });
    QCOMPARE(fwHost->buddyRequests.size(), 1);
    net.run(20);   // the search goes on: more offers, while the first connect runs
    QVERIFY2(fw->counters().buddyOffers >= 2, qPrintable(log.join(QLatin1Char('\n'))));
    QCOMPARE(fwHost->buddyRequests.size(), 1);
    // the plugin: the connection closed before the handshake
    fwHost->connecting = false;
    fw->buddyConnectFailed(fwHost->buddyRequests.first().first, QStringLiteral("connection closed before the handshake (refused)"));   // api
    net.run(3);
    QVERIFY2(fwHost->buddyRequests.size() == 2, qPrintable(QStringLiteral("the next offer was not tried; the log:\n") + log.join(QLatin1Char('\n'))));
    QVERIFY(fwHost->buddyRequests[1].first != fwHost->buddyRequests[0].first);
    QCOMPARE(fw->counters().buddyConnectFailures, quint64(1));   // api
    QVERIFY(log.join(QLatin1Char('\n')).contains(QLatin1String("buddy connect failed: connection closed before the handshake (refused)")));   // api
    // no result at all: after 90 s it counts as failed and the next one goes
    fwHost->connecting = false;   // the plugin's own connect timeout came first
    net.run(100, [&] { return fwHost->buddyRequests.size() >= 3; });
    QVERIFY2(fwHost->buddyRequests.size() == 3, qPrintable(log.join(QLatin1Char('\n'))));   // api
    QCOMPARE(fw->counters().buddyConnectFailures, quint64(2));   // api
    // the third works
    fw->buddyConnected(fwHost->buddyRequests[2].first, fwHost->buddyRequests[2].second);
    QVERIFY(fw->hasBuddy());
    QVERIFY(fw->buddyOffersWaiting() == 0);   // api
    QVERIFY(log.last().contains(QLatin1String("buddy found after 1 search(es)")));   // api
}

// Item 1 through the plugin: a firewalled instance that takes no loopback address as an eD2k source refuses every offer
// at once. Before: silently (no line, no count, no other offer). Now the line says so, without the address, the node
// counts it and tries the next offer
void TstKad::buddyOfferRefusedByThePlugin()
{
    std::vector<std::unique_ptr<KadInstance>> inst;
    const int N = 4, SHARER = 3;
    for (int i = 0; i < N; ++i)
        inst.push_back(std::make_unique<KadInstance>(i == SHARER, i == SHARER, i == SHARER ? 5 : 3600, false, i != SHARER));
    for (int i = 1; i < N; ++i) inst[size_t(i)]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[0]->udp()), QString());
    inst[0]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[1]->udp()), QString());
    QStringList log;
    connect(inst[SHARER]->kad.get(), &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    KadNode *sharer = inst[SHARER]->kad->node();
    const bool refused = waitUntil([&] { return log.join(QLatin1Char('\n')).contains(QLatin1String("buddy offer not taken")); }, 90000);
    qInfo("offers %llu", sharer->counters().buddyOffers);
    QVERIFY2(sharer->counters().buddyOffers >= 1, qPrintable(log.join(QLatin1Char('\n'))));
    QVERIFY2(refused, qPrintable(QStringLiteral("a refused offer said nothing; the log:\n") + log.join(QLatin1Char('\n'))));
    QVERIFY(log.join(QLatin1Char('\n')).contains(QLatin1String("buddy offer not taken: the address is not one we connect to")));
    for (const QString &l : std::as_const(log)) if (l.contains(QLatin1String("buddy"))) QVERIFY2(!l.contains(QLatin1String("127.0.0.1")), qPrintable(l));
    QVERIFY(waitUntil([&] { return sharer->counters().buddyConnectFailures >= 1; }, 5000));   // api
    QVERIFY(log.join(QLatin1Char('\n')).contains(QLatin1String("buddy connect failed: not started")));   // api
    QVERIFY(!sharer->hasBuddy());
    // the Connection Test row: searches and requests apart
    sharer->setSharedFiles({sampleFile(QStringLiteral("debian 12 netinst.iso"), 1)});
    const mx::PluginDiagnostics d = inst[SHARER]->kad->diagnostics();   // api-begin
    QString row;
    for (const mx::DiagItem &it : d.items) if (it.id == QLatin1String("kad.buddy")) row = it.details;
    QVERIFY2(row.contains(QLatin1String("searches 1, requests")) && row.contains(QLatin1String("connects failed")), qPrintable(row));
    // the Published row says first why nothing is published (firewalled, no buddy): an old keyword entry found by
    // others leads nowhere (seen with a real aMule: the keyword found, 0 sources)
    mx::DiagItem pub;
    for (const mx::DiagItem &it : d.items) if (it.id == QLatin1String("kad.publish")) pub = it;
    QVERIFY2(pub.details.startsWith(QLatin1String("your port is closed and no buddy was found yet")), qPrintable(pub.details));
    QCOMPARE(pub.level, mx::DiagLevel::Limited);   // api-end
}

// Item 3, the keyword packets. eMule and aMule take at most 3 PUBLISH_KEY_REQ a minute from one address (PacketTracking:
// more are dropped, more than 15 ban the address, eMule on eD2k too) and receive into 5,000 bytes (eMule; aMule 16,384).
// Before: a keyword's files went to each node in packets of up to 3,800 bytes unpacked, as many as it took (150 files
// with long names: 10 and more), so a receiver dropped most of them. Now: at most 3 packets per node, each at most 4,000
// bytes as sent, the rest in the keyword's next lookup 5 minutes later
void TstKad::keywordPacketsPerNode_data()
{
    QTest::addColumn<bool>("packable");
    QTest::newRow("names that pack well") << true;
    QTest::newRow("names that do not pack") << false;
}

void TstKad::keywordPacketsPerNode()
{
    QFETCH(bool, packable);
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    const KadId word = kadKeywordHash(QStringLiteral("ubuntu"));
    for (int i = 0; i < 30; ++i)
        addSimNode(net, nodes, QStringLiteral("20.36.%1.1").arg(i), idInRegion(regionOf(word), "kw " + QByteArray::number(i)), helperConfig(false));
    // and 170 elsewhere: the lookups of the other keywords and of the sources (one of each kind every 2 s) spread over
    // them; in a smaller network they all end at the same few nodes, more KADEMLIA2_REQ than those take
    for (int i = 0; i < 170; ++i)
        addSimNode(net, nodes, QStringLiteral("20.37.%1.1").arg(i), KadId::fromHash(md4("kw other " + QByteArray::number(i))), helperConfig(false));
    SimNode *pubHost = addSimNode(net, nodes, QStringLiteral("20.30.3.1"), KadId::fromHash(md4(QByteArray("kw publisher"))), helperConfig(false));
    KadNode *pub = pubHost->node.get();
    QStringList debug;
    connect(pub, &KadNode::debugMessage, this, [&](const QString &l) { debug << QStringLiteral("%1 %2").arg(net.nowMs / 1000).arg(l); });   // api
    QVERIFY(bootSim(net, nodes));
    QList<mx::SharedFile> files;
    QRandomGenerator rng(packable ? 11 : 12);
    for (int i = 0; i < 150; ++i) {
        QString tail;
        if (packable) {
            tail = QStringLiteral("big buck bunny open movie edition with surround sound and extra subtitles reel %1 of 150").arg(i);
        } else {
            static const char *const abc = "abcdefghijklmnopqrstuvwxyz0123456789";
            for (int k = 0; k < 170; ++k) tail += QLatin1Char(abc[rng.bounded(36)]);
        }
        files << sampleFile(QStringLiteral("ubuntu-24.04.1-desktop-amd64 %1.iso").arg(tail), i);
    }
    pub->setSharedFiles(files);
    net.recordSent = true;
    // until every file is under the keyword on some node, at most 40 virtual minutes
    auto storedFiles = [&] {
        QSet<QByteArray> got;
        for (auto &n : nodes) {
            if (n.get() == pubHost) continue;
            for (const SearchResEntry &r : n->node->index().keywordResults(word, QByteArray(), 0, 100000, net.nowMs / 1000 + 1700000000))
                got.insert(r.answer.toHash());
        }
        return int(got.size());
    };
    // until every file is under the keyword on some node, at most 90 virtual minutes (the keyword lookups that find no
    // node in reach run up to 45 s each, 6 at once: the 150 other keywords of the names take some time), then until the
    // lookup has ended
    net.run(90 * 60, [&] { return storedFiles() == 150; });
    net.run(200);
    int packets = 0, biggest = 0;
    QSet<quint32> to;
    for (const SimNet::Sent &s : net.sent)
        if (s.from == pubHost->ip && s.op == KADEMLIA2_PUBLISH_KEY_REQ && s.target == word) { ++packets; biggest = qMax(biggest, s.wire); to.insert(s.to); }
    quint64 flood = 0;   // the receivers drop what is over eMule's limit
    for (auto &n : nodes) flood += n->node->counters().droppedFloodPublish;   // api
    const int worst = worstPerMinute(net, pubHost->ip, KADEMLIA2_PUBLISH_KEY_REQ, word, false);
    qInfo("%s: %d files of 150 stored, %d packets to %d nodes, at most %d to one node in a minute, the biggest %d bytes, %llu dropped as flood",
          packable ? "packable" : "not packable", storedFiles(), packets, int(to.size()), worst, biggest, flood);
    QVERIFY2(worst <= 3, qPrintable(QStringLiteral("%1 packets of one keyword to one node in a minute").arg(worst)));
    QVERIFY2(biggest <= 4100, qPrintable(QString::number(biggest)));
    QCOMPARE(flood, quint64(0));   // api
    QCOMPARE(storedFiles(), 150);
    // the debug line of each lookup: answers counted by node (the 3 packets a node gets are answered 3 times)
    int lines = 0;   // api-begin
    const QString prefix = QStringLiteral("keyword %1: ").arg(word.toHex().left(8));
    for (const QString &l : std::as_const(debug)) {
        const int at = l.indexOf(prefix);
        if (at < 0) continue;
        ++lines;
        static const QRegularExpression re(QStringLiteral("(\\d+) of (\\d+) files stored on (\\d+) of (\\d+) nodes asked, (\\d+) s"));
        const auto m = re.match(l);
        QVERIFY2(m.hasMatch(), qPrintable(l));
        const qint64 end = l.left(l.indexOf(QLatin1Char(' '))).toLongLong() * 1000, start = end - m.captured(5).toLongLong() * 1000 - 1000;
        QSet<quint32> answered;
        for (const SimNet::Sent &s : net.sent)
            if (s.to == pubHost->ip && s.op == KADEMLIA2_PUBLISH_RES && s.target == word && s.ms >= start && s.ms <= end + 1000) answered.insert(s.from);
        QCOMPARE(m.captured(3).toInt(), int(answered.size()));
        QVERIFY(m.captured(3).toInt() <= m.captured(4).toInt());
        // 30 nodes in reach: each lookup stores on 10 (counted per packet, 3 answers of one node, it stopped after 4). A
        // lookup that came to know 9 of them asks 9 (seen once: 150 of 150 files on 9 of 9 nodes)
        QVERIFY2(m.captured(3).toInt() >= 8, qPrintable(l));
    }
    QVERIFY(lines >= 1);
    QVERIFY(packable || pub->counters().keywordFilesDeferred > 0);   // api-end
}

// Item 3, a restart. Before: what nodes stored was known only for the session; after a start nothing counted as
// published and everything went out again. Now kadpublish.dat keeps it: published at once, nothing sent before it is due
void TstKad::publishStateSurvivesRestart()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 40; ++i)
        addSimNode(net, nodes, QStringLiteral("10.38.%1.1").arg(i), KadId::fromHash(md4("restart " + QByteArray::number(i))), helperConfig(true, true));
    KadConfig cfg = helperConfig(true, true);
    SimNode *host = addSimNode(net, nodes, QStringLiteral("10.30.4.1"), KadId::fromHash(md4(QByteArray("restart publisher"))), cfg);
    cfg.dataDir = host->dir.path();
    QVERIFY(bootSim(net, nodes));
    QList<mx::SharedFile> files;
    for (int i = 0; i < 20; ++i) files << sampleFile(QStringLiteral("debian-12.%1.0-amd64-netinst.iso").arg(i), i);
    host->node->setSharedFiles(files);
    const int words = host->node->publishedKeywordCount();
    net.run(1800, [&] { return host->node->publishedFileCount() == 20 && host->node->storedKeywordCount() == words; });
    QCOMPARE(host->node->publishedFileCount(), 20);
    QCOMPARE(host->node->storedKeywordCount(), words);
    const qint64 firstStored = net.nowMs;
    const KadPublishState before = host->node->publishState(files[0]);   // api
    QVERIFY(before.published && before.nodes >= 1 && before.via == KadPublishState::Via::Open);   // api
    host->node->stop();
    net.run(60);
    host->node = std::make_unique<KadNode>(host, cfg);
    host->node->start();
    host->node->setSharedFiles(files);
    net.run(120, [&] { return host->node->connected(); });
    QVERIFY(host->node->connected());
    QVERIFY2(host->node->publishedFileCount() == 20, qPrintable(QStringLiteral("%1 of 20 published after the restart").arg(host->node->publishedFileCount())));
    QCOMPARE(host->node->storedKeywordCount(), words);
    const KadPublishState after = host->node->publishState(files[0]);   // api-begin
    QCOMPARE(after.storedAt, before.storedAt);
    QCOMPARE(after.nodes, before.nodes);
    QCOMPARE(after.expiresAt, before.storedAt + 5 * 3600);
    QCOMPARE(after.dueAt, before.storedAt + 5 * 3600 - 600);   // api-end
    // nothing goes out again before it is due
    net.recordSent = true;
    net.run(30 * 60);
    int again = 0;
    for (const SimNet::Sent &s : net.sent)
        if (s.from == host->ip && (s.op == KADEMLIA2_PUBLISH_SOURCE_REQ || s.op == KADEMLIA2_PUBLISH_KEY_REQ)) ++again;
    QVERIFY2(again == 0, qPrintable(QStringLiteral("%1 publish packets in the 30 min after the restart").arg(again)));
    // and the entries are renewed before they end: 5 h after the first store every file is still published
    net.run(int((firstStored + 5 * 3600 * 1000 - net.nowMs) / 1000) + 120);
    QCOMPARE(host->node->publishedFileCount(), 20);
    QVERIFY(host->node->publishState(files[0]).storedAt > before.storedAt);   // api
}

// Item 3, a buddy change. Every change makes all sources due (their entries name the old buddy). Before: the walk
// through the files started again at the first file in hash order with every library update (one each 2 s while a
// library hashes), so with changes coming often the same files went out each time and the others waited. Now the file
// that waited longest goes first
void TstKad::buddyChangeRepublishOrder()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 40; ++i)
        addSimNode(net, nodes, QStringLiteral("10.39.%1.1").arg(i), KadId::fromHash(md4("order " + QByteArray::number(i))), helperConfig(true, true));
    KadConfig fwCfg = firewalledConfig(true, true);
    fwCfg.buddies = false;   // the buddies come from the test
    SimNode *fwHost = addSimNode(net, nodes, QStringLiteral("10.30.5.1"), KadId::fromHash(md4(QByteArray("order firewalled"))), fwCfg);
    KadNode *fw = fwHost->node.get();
    QVERIFY(bootSim(net, nodes));
    QList<mx::SharedFile> files;
    for (int i = 0; i < 300; ++i) files << sampleFile(QStringLiteral("bbb_sunflower_1080p_30fps_normal part%1.mp4").arg(i), i);
    fw->setSharedFiles(files);
    fw->buddyConnected(nodes[0]->ip, nodes[0]->port);
    net.run(3 * 3600, [&] { return fw->publishedFileCount() == 300; });
    QCOMPARE(fw->publishedFileCount(), 300);
    int unpublishedAfterChange = -1;
    auto changeBuddy = [&](int helper) -> QSet<KadId> {
        fw->setSharedFiles(files);   // the library pushes its list again
        fw->buddyLost();
        fw->buddyConnected(nodes[size_t(helper)]->ip, nodes[size_t(helper)]->port);
        unpublishedAfterChange = qMax(unpublishedAfterChange, fw->publishedFileCount());
        net.sent.clear();
        net.recordSent = true;
        net.run(120);   // 60 starts (one each 2 s): a fifth of the files
        QSet<KadId> out;
        for (const SimNet::Sent &s : net.sent) if (s.from == fwHost->ip && s.op == KADEMLIA2_PUBLISH_SOURCE_REQ) out.insert(s.target);
        return out;
    };
    const QSet<KadId> second = changeBuddy(1);
    const QSet<KadId> third = changeBuddy(2);
    QCOMPARE(unpublishedAfterChange, 0);   // entries that name another buddy do not count
    const int both = int(QSet<KadId>(second).intersect(third).size());
    qInfo("after the 2nd buddy %d files went out first, after the 3rd %d, %d of them the same", int(second.size()), int(third.size()), both);
    QVERIFY(second.size() >= 5 && third.size() >= 5);
    QVERIFY2(both == 0, qPrintable(QStringLiteral("%1 files went out first after both changes: the others waited").arg(both)));
    net.run(3 * 3600, [&] { return fw->publishedFileCount() == 300; });
    QCOMPARE(fw->publishedFileCount(), 300);
}

// Item 4: what the plugin can say about each file
void TstKad::publishStateReasons()
{
    using R = KadPublishState::Reason;   // api-begin
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 30; ++i)
        addSimNode(net, nodes, QStringLiteral("10.40.%1.1").arg(i), KadId::fromHash(md4("reasons " + QByteArray::number(i))), helperConfig(true, true));
    KadConfig fwCfg = firewalledConfig(true, true);
    fwCfg.buddies = false;
    SimNode *fwHost = addSimNode(net, nodes, QStringLiteral("10.30.6.1"), KadId::fromHash(md4(QByteArray("reasons firewalled"))), fwCfg);
    KadConfig offCfg = helperConfig(true, true);
    offCfg.publish = false;
    SimNode *offHost = addSimNode(net, nodes, QStringLiteral("10.30.7.1"), KadId::fromHash(md4(QByteArray("reasons publishing off"))), offCfg);
    KadNode *fw = fwHost->node.get();
    QList<mx::SharedFile> files;
    for (int i = 0; i < 40; ++i) files << sampleFile(QStringLiteral("ubuntu-22.04.5-live-server-amd64 copy%1.iso").arg(i), i);
    fw->setSharedFiles(files);
    offHost->node->setSharedFiles(files);
    QCOMPARE(fw->publishState(files[0]).reason, R::NotConnected);
    mx::SharedFile noHash = files[1];
    noHash.hashes.ed2k.clear();
    QCOMPARE(fw->publishState(noHash).reason, R::NoHashOrName);
    QCOMPARE(fw->publishState(sampleFile(QStringLiteral("not shared.iso"), 99)).reason, R::NotShared);
    QVERIFY(bootSim(net, nodes));
    net.run(120, [&] { return fw->publishState(files[0]).reason != R::SelfLookupPending; });
    QCOMPARE(fw->publishState(files[0]).reason, R::FirewalledNoBuddy);
    QCOMPARE(offHost->node->publishState(files[0]).reason, R::PublishingOff);
    fw->buddyConnected(nodes[0]->ip, nodes[0]->port);
    net.run(4);
    int waiting = 0, publishing = 0;
    for (const mx::SharedFile &f : files) {
        const R r = fw->publishState(f).reason;
        waiting += r == R::WaitingForTurn;
        publishing += r == R::Publishing || r == R::None;
    }
    qInfo("4 s after the buddy came: %d publishing or published, %d waiting for their turn", publishing, waiting);
    QVERIFY(waiting > 0 && publishing > 0);
    net.run(1800, [&] { return fw->publishedFileCount() == 40; });
    const KadPublishState s = fw->publishState(files[0]);
    QVERIFY(s.published && s.reason == R::None && s.via == KadPublishState::Via::Buddy);
    QVERIFY(s.nodes >= 1 && s.storedAt > 0 && s.expiresAt == s.storedAt + 5 * 3600 && s.dueAt == s.expiresAt - 600);
    QVERIFY(s.keywords >= 3 && s.keywordsAlive >= 1 && s.keywordsExpireAt == s.keywordsStoredAt + 24 * 3600);
    fw->buddyLost();
    QCOMPARE(fw->publishState(files[0]).reason, R::BuddyLost);
    QVERIFY(!fw->publishState(files[0]).published);   // api-end
}

// Item 3, the size: 5,000 files on an open node, 15 % of the nodes gone (their lookups wait for time-outs). All published
// and kept: after 6 h and after 7 h (each entry renewed before its 5 h end) at least 99 % of the files and keywords
void TstKad::largeLibraryKeptAlive()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 120; ++i)
        addSimNode(net, nodes, QStringLiteral("10.41.%1.1").arg(i), KadId::fromHash(md4("large " + QByteArray::number(i))), helperConfig(true, true));
    SimNode *host = addSimNode(net, nodes, QStringLiteral("10.30.8.1"), KadId::fromHash(md4(QByteArray("large publisher"))), helperConfig(true, true));
    KadNode *pub = host->node.get();
    QVERIFY(bootSim(net, nodes));
    for (int i = 100; i < 118; ++i) net.offline.insert(nodes[size_t(i)]->ip);
    static const char *const words[] = {"bunny", "sintel", "tears", "steel", "elephants", "dream", "spring", "agent", "cosmos", "laundromat",
                                        "debian", "ubuntu", "netinst", "desktop", "server", "live", "amd64", "arm64", "i386", "dvd"};
    QList<mx::SharedFile> files;
    for (int i = 0; i < 5000; ++i)
        files << sampleFile(QStringLiteral("%1 %2 %3 take%4.mkv").arg(QLatin1String(words[i % 20]), QLatin1String(words[(i / 20) % 20]),
                                                                       QLatin1String(words[(i / 400) % 20])).arg(i), i);
    pub->setSharedFiles(files);
    const int keywords = pub->publishedKeywordCount();
    QElapsedTimer real;
    real.start();
    qint64 allAt = -1;
    for (int m = 1; m <= 7 * 60; ++m) {
        net.run(60);
        if (allAt < 0 && pub->publishedFileCount() == 5000) allAt = m;
        if (m == 6 * 60 || m == 7 * 60) {
            qInfo("%d h: %d of 5000 files and %d of %d keywords published (all files after %lld min), %lld s real",
                  m / 60, pub->publishedFileCount(), pub->storedKeywordCount(), keywords, allAt, real.elapsed() / 1000);
            QVERIFY(allAt > 0 && allAt <= 180);   // the pace: 5,000 starts, one each 2 s, 167 min
            QVERIFY(pub->publishedFileCount() >= 4950);
            QVERIFY(pub->storedKeywordCount() >= keywords * 99 / 100);
        }
    }
    qInfo("stores %llu, unanswered %llu, keyword files deferred %llu", pub->counters().storesDone, pub->counters().storesUnanswered,   // api
          pub->counters().keywordFilesDeferred);   // api
}

// Item 3, found against real aMule 2.3.3 (status file, run 10): with only a few contacts every store lookup opens with a
// KADEMLIA2_REQ to the same nodes. One source and one keyword lookup start each 2 s; eMule's 3 lookups at once (each
// held about 40 s) let it start only about 4.5 a minute, OctoMX's 20 at once all 30. aMule took 10 KADEMLIA2_REQ a
// minute from us and banned the address above 50 (PacketTracking). A public network of 4 nodes, an open publisher with
// 100 files: no node gets more than 10 KADEMLIA2_REQ from it in any minute, none is dropped as flood, and publishing
// of files and keywords still goes on.
void TstKad::storeLookupsKeepNodesUnderTheirLimit()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 4; ++i)
        addSimNode(net, nodes, QStringLiteral("20.38.%1.1").arg(i), KadId::fromHash(md4("few " + QByteArray::number(i))), helperConfig(true));
    SimNode *host = addSimNode(net, nodes, QStringLiteral("20.30.9.1"), KadId::fromHash(md4(QByteArray("few publisher"))), helperConfig(true));
    KadNode *pub = host->node.get();
    QVERIFY(bootSim(net, nodes));
    net.run(120);   // the start lookups are over
    QList<mx::SharedFile> files;
    for (int i = 0; i < 100; ++i) files << sampleFile(QStringLiteral("debian 12 netinst take%1.iso").arg(i), i);
    pub->setSharedFiles(files);
    net.recordSent = true;
    net.run(30 * 60);
    quint64 flood = 0;
    for (auto &n : nodes) if (n.get() != host) flood += n->node->counters().droppedFlood;
    const int worst = worstPerMinute(net, host->ip, KADEMLIA2_REQ);
    qInfo("30 virtual min, 4 nodes: at most %d KADEMLIA2_REQ to one node in a minute, %llu dropped as flood, %d of 100 files and "
          "%d of %d keywords published, %llu turns held",
          worst, flood, pub->publishedFileCount(), pub->storedKeywordCount(), pub->publishedKeywordCount(), pub->counters().storeStartsHeld);   // api
    QVERIFY2(worst <= 10, qPrintable(QStringLiteral("%1 KADEMLIA2_REQ to one node in a minute").arg(worst)));
    QCOMPARE(flood, quint64(0));
    QVERIFY(pub->publishedFileCount() >= 50);
    // both kinds get turns: the request budget frees 60 s after a send, 30 turns later, so a fixed alternation gave
    // every freed turn to the same kind (seen with aMule: 22 source lookups, 1 keyword lookup in 6 min)
    QVERIFY(pub->storedKeywordCount() >= pub->publishedKeywordCount() / 2);
}

// [share-ed2k] 1c as eMule (ListenSocket.cpp OP_CALLBACK: theApp.sharedfiles->GetFileByID, else
// theApp.downloadqueue->GetFileByID): a Kad callback through our buddy for a file we are still downloading is taken as
// for a complete file. It was dropped ("not our buddy ID or not a shared file"): a firewalled OctoMX never uploaded a
// part file to anyone who found it by Kad.
void TstKad::callbackForPartFile()
{
    KadInstance k(true);
    QTemporaryDir dir;
    const QString path = makeRandomFile(dir.filePath(QStringLiteral("running.bin")), 2 * 9728000 + 10);
    const mx::SharedFile f = k.lib.addPartial(path, {{0, 9728000}});
    k.core->ensureDownload(QStringLiteral("running"), f.hashes, f.size, f.name);
    KadNode *n = k.kad->node();
    QVERIFY(n);
    const QByteArray check = n->buddyId().toWire();
    const QByteArray fileWire = KadId::fromHash(f.hashes.ed2k).toWire();
    QVERIFY2(n->checkCallback(check, fileWire), "a callback for a file still downloading is dropped");
    // still nothing for a file that is neither shared nor downloaded, or for another ID
    QVERIFY(!n->checkCallback(check, KadId::fromHash(md4(QByteArray("neither"))).toWire()));
    QVERIFY(!n->checkCallback(KadId::fromHash(md4(QByteArray("another node"))).toWire(), fileWire));
    // the download is cancelled: no longer
    k.lib.removePartial(f.hashes.ed2k);
    QVERIFY(!n->checkCallback(check, fileWire));
}

QTEST_GUILESS_MAIN(TstKad)
#include "tst_kad.moc"

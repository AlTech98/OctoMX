// SPDX-License-Identifier: GPL-3.0-or-later
// Kad (eMule Kademlia 2) tests: IDs, wire codecs, obfuscation vectors, routing rules, nodes.dat,
// keywords, index, lookups on a simulated 200-node network, and real plugin instances on loopback.
#include "ed2k_core.h"
#include "mx/net_policy.h"
#include "ed2k_io.h"
#include "ed2k_opcodes.h"
#include "ed2k_peer.h"
#include "ed2k_plugin_impl.h"
#include "ed2k_search.h"
#include "ed2k_source.h"
#include "ed2k_tags.h"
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
#include <QtCore/QScopeGuard>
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
    void buddyComesAndGoesLargeLibrary();   // [kad-616]
    void publishInfoThroughTheBuddy();   // [kad-616]
    void buddyKeptByAnEmuleBuddy();   // [kad-616] r2
    void buddyLinkKeptThroughAnUpload_data();   // [kad-616] r2
    void buddyLinkKeptThroughAnUpload();   // [kad-616] r2
    void servedBuddyLinkKept();   // [kad-616] r2
    void buddyHeldForHoursLargeLibrary();   // [kad-616] r2
    void buddyLinkKeptWhenTheBuddyIsASource();   // [kad-616] review
    void servedBuddyLinkSlotNotGivenAgainUnasked();   // [kad-616] review
    void buddyLinkKeptOnAFullQueue();   // [kad-616] r3
    void keptLinkTimeoutsWithProductionTimes();   // [kad-616] r3
    void servedNodeTakenBackWhenItAsksAgain();   // [kad-616] r3
    void servedBuddyNeedsItsAddress();   // [kad-616] r3
    void publishInfoBuddyLostAcrossStates();   // [kad-616] r3
    void buddyLetGoWhenReachable();   // [kad-616] r3
    void buddyNotFirewallCheckedOnASecondConnection();   // [kad-616] r3
    void buddyGivenUpWhenItConnectsAgain();   // [kad-616] r3
    void sharedConnectionNotClosedUnderOurDownload();   // [kad-616] review r3
    void buddyLinkKeptWhenTheBuddyHasTwoOfOurFiles();   // [kad-616] review r3
    void liveServedLinkKeptOnAFindBuddyRequest();   // [kad-616] review r3
    void secondSourceGetsItsTurn_data();   // [kad-616] r4
    void secondSourceGetsItsTurn();
    void uploadTimeoutKeptUnderASource();   // [kad-616] r4
    void queuedClientKeepsTheConnectionAfterOurSource();   // [kad-616] r4
    void queuedClientOfferedTheSlotOnItsOtherConnection();   // [kad-616] r4
    void plainRetryTakesTheOpenConnection();   // [kad-616] r4
    void twoSourcesOpenedTogetherUseOneConnection();   // [kad-616] review r4
    void handOverAloneOnAPlainConnection();   // [kad-616] review r4
    void buddyLinkUploadSurvivesKadStop();   // [kad-616] review r4
    void waitersConnectOnceWhenTheConnectionCloses();   // [kad-616] review r4
    void pendingConnectFailsEndsTheWaiters_data();   // [kad-616] r5, r6
    void pendingConnectFailsEndsTheWaiters();
    void holderClosedByUsOneWaiterDials();   // [kad-616] r6
    void adoptedUploadCallOutlivesItsSource();   // [kad-616] r6
    void adoptedFirewallCheckOutlivesItsSource();   // [kad-616] r6
    void kadRestartDuringBuddyHelloTakesNoOldBuddy();   // [kad-616] r6
    void kadPublishedRowCountsCopies();   // [kad-616] r6
    void orphanedBuddyConnectEndsByItsHelloTimeout();   // [kad-616] review r6
    void releasedBuddyLinkLeavesTheNextConnectAlone();   // [kad-616] r5
    void queueFullLeavesOurDownloadsConnection();   // [kad-616] r5
    void reachableKeepsTheLinkOurDownloadRunsOn();   // [kad-616] r5
    void firewallCheckConnectionLeftToOurSource();   // [kad-616] r5
    void slotWaitsForOurConnectionBeingMade();   // [kad-616] r5
    void publishPaceInsideNodeLimits_data();   // [kad-616] r5
    void publishPaceInsideNodeLimits();
    void publishPaceFastRoundStartsAndEnds();   // [kad-616] r5
    void adoptedBuddyConnectOutlivesItsSource();   // [kad-616] review r5
    void kadStopDuringBuddyHelloTakesNoBuddy();   // [kad-616] review r5
    void publishPaceAtAnEmuleNode_data();   // [kad-616] review r5
    void publishPaceAtAnEmuleNode();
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
    // buddies false: no buddy search and no buddy served (a test hands the node its buddy)
    explicit KadInstance(bool firewalled = false, bool udpFirewalled = false, int findBuddyDelay = 5, bool checks = false,
                         bool lanTcp = true, bool buddies = true)
    {
        settings.setValue(QStringLiteral("kad/buddies"), buddies);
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
        net.run(120);   // r5: 120 starts (one a second: after a change every entry is due), two fifths of the files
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
// and kept: after 6 h and after 7 h (each entry renewed before its 5 h end) at least 99 % of the files and keywords.
// r5: the first round at the faster pace (one start a second while a quarter or 150 files are due) takes 95 minutes
// instead of 168, and its entries, due again five hours later at that rate, are renewed at that pace too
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
            QVERIFY(allAt > 0 && allAt <= 105);   // r5 the pace: 5,000 starts, one a second, 83 min (at one each 2 s: 168, limit 180)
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

// [kad-616] the report: a firewalled node with 1,200 files and a buddy now and then (on the public network the first
// buddy came after 56 minutes, was held 33 and the next took about 50). A source entry of a firewalled node names its
// buddy (TAG_SERVERIP / TAG_SERVERPORT, as eMule: KnownFile PublishSrc stores again when the buddy changes), so when
// the buddy goes no entry leads to us and none counts; with the next buddy every file is stored again, r5: one start a
// second (all are due). Published over time is a saw tooth: 0 without a buddy, up to 60 more a minute with one. The firewall checks run
// for real here (no tester answers: TCP and UDP firewalled, the UDP test times out each hour) and the hourly recheck
// and one asked for by the Connection Test fall into buddy sessions: they must not put the stored files back.
// 15 % of the nodes are gone (their lookups wait for time-outs); the node keeps the default datagram rate (80/s).
void TstKad::buddyComesAndGoesLargeLibrary()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 120; ++i)
        addSimNode(net, nodes, QStringLiteral("10.43.%1.1").arg(i), KadId::fromHash(md4("churn " + QByteArray::number(i))), helperConfig(true, true));
    KadConfig fwCfg = helperConfig(true, true);
    fwCfg.firewallChecks = true;   // nobody connects back and no UDP tester can be found: firewalled for both
    fwCfg.maxPacketsPerSec = KadConfig().maxPacketsPerSec;
    fwCfg.buddies = false;         // the buddies come from the test
    SimNode *fwHost = addSimNode(net, nodes, QStringLiteral("10.30.10.1"), KadId::fromHash(md4(QByteArray("churn firewalled"))), fwCfg);
    KadNode *fw = fwHost->node.get();
    QList<qint64> udpTimeouts;     // virtual minutes
    connect(fw, &KadNode::logMessage, this, [&](const QString &l) {
        if (l.startsWith(QLatin1String("UDP firewall test timed out"))) udpTimeouts << net.nowMs / 60000;
    });
    QVERIFY(bootSim(net, nodes));
    for (int i = 100; i < 118; ++i) net.offline.insert(nodes[size_t(i)]->ip);
    static const char *const words[] = {"sample", "show", "river", "stone", "harbor", "lantern", "meadow", "orbit", "canyon", "willow",
                                        "copper", "violet", "summit", "falcon", "garden", "marble", "thunder", "island", "cedar", "comet"};
    QList<mx::SharedFile> files;
    for (int i = 0; i < 1200; ++i)
        files << sampleFile(QStringLiteral("%1 %2 %3 episode%4.mkv").arg(QLatin1String(words[i % 20]), QLatin1String(words[(i / 20) % 20]),
                                                                          QLatin1String(words[(i / 400) % 20])).arg(i), i);
    fw->setSharedFiles(files);
    const qint64 t0 = net.nowMs / 60000;
    auto perFile = [&] { int n = 0; for (const mx::SharedFile &f : files) n += fw->filePublished(f.hashes.ed2k); return n; };
    // three buddies: each comes at buddyAt (minutes from now), is held 33 minutes, the next comes 50 minutes later
    const int held = 33, gap = 50, buddyAt[] = {20, 20 + 33 + 50, 20 + 2 * (33 + 50)};
    QList<int> atLoss, sawTooth;
    qint64 sum = 0, cycleMinutes = 0;
    int prev = 0;
    QStringList row;
    for (int m = 1; m <= buddyAt[2] + held + 5; ++m) {
        for (int k = 0; k < 3; ++k) {
            if (m == buddyAt[k]) fw->buddyConnected(nodes[size_t(k)]->ip, nodes[size_t(k)]->port);
            if (m == buddyAt[k] + held) { atLoss << fw->publishedFileCount(); fw->buddyLost(); prev = 0; }
        }
        if (m == buddyAt[0] + 20) fw->recheckFirewall();   // the Connection Test's Test Now during a buddy session
        net.run(60);
        const int pub = fw->publishedFileCount();
        QCOMPARE(perFile(), pub);   // the per-file view ("Where Is This Shared?") and the count of the status are one test
        QVERIFY2(fw->firewalled() && !fw->directCallbackPossible(), qPrintable(QString::number(m)));
        if (fw->hasBuddy()) {   // nothing while a buddy is held puts stored files back (entries live 5 hours)
            QVERIFY2(pub >= prev, qPrintable(QStringLiteral("minute %1: %2 published, %3 a minute before").arg(m).arg(pub).arg(prev)));
        } else {
            QCOMPARE(pub, 0);
        }
        prev = pub;
        if (m >= buddyAt[1] && m < buddyAt[2]) { sum += pub; ++cycleMinutes; }   // one whole cycle: buddy 33 min, none 50
        if (m % 10 == 0) row << QStringLiteral("%1:%2%3").arg(m).arg(pub).arg(fw->hasBuddy() ? QStringLiteral("b") : QString());
    }
    qInfo("published over time (minute:files, b = buddy held): %s", qPrintable(row.join(QLatin1Char(' '))));
    qInfo("published when each buddy went: %d %d %d; over a whole cycle %lld on average; UDP test timed out at minutes %s (buddies at %lld, %lld, %lld)",
          atLoss.value(0), atLoss.value(1), atLoss.value(2), cycleMinutes ? sum / cycleMinutes : 0,
          qPrintable([&] { QStringList l; for (qint64 v : udpTimeouts) l << QString::number(v); return l.join(QLatin1Char(' ')); }()),
          t0 + buddyAt[0], t0 + buddyAt[1], t0 + buddyAt[2]);
    // r5 the pace: one start a second, all 1,200 within the 33 minutes (one each 2 s: 988 of them, the average over a
    // cycle 201; now about 330)
    QCOMPARE(atLoss.size(), 3);
    for (int n : atLoss) QVERIFY2(n == 1200, qPrintable(QString::number(n)));
    QVERIFY2(sum / cycleMinutes >= 300, qPrintable(QString::number(sum / cycleMinutes)));
    // the UDP test ran again inside buddy sessions (the hourly recheck and Test Now): its first 6 minutes say "not UDP
    // firewalled" again (aMule's rule), and that changed nothing above
    int inSession = 0;
    for (qint64 t : udpTimeouts)   // the test's 6 minutes [t - 6, t] overlap a session
        for (int k = 0; k < 3; ++k) if (t > t0 + buddyAt[k] && t - 6 < t0 + buddyAt[k] + held) ++inSession;
    QVERIFY2(inSession >= 2, qPrintable(QString::number(inSession)));
    Q_UNUSED(gap)
}

// [kad-616] "Where Is This Shared?" through the real plugin, firewalled: no buddy yet, a buddy (the file stored through
// it, with the nodes that answered and its end), the buddy lost. Before: a confirmed file had no count and no time, and
// after the loss every file said "no buddy was found yet" (the node knew the buddy was lost: KadPublishState::BuddyLost)
void TstKad::publishInfoThroughTheBuddy()
{
    using mx::PublishReason;
    using mx::PublishState;
    std::vector<std::unique_ptr<KadInstance>> inst;
    const int N = 4, SHARER = 2;
    for (int i = 0; i < N; ++i) inst.push_back(std::make_unique<KadInstance>(i == SHARER, i == SHARER, i == SHARER ? 3600 : 5));
    for (int i = 1; i < N; ++i) inst[size_t(i)]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[0]->udp()), QString());
    inst[0]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[1]->udp()), QString());
    KadPlugin *plugin = inst[SHARER]->kad.get();
    KadNode *sharer = plugin->node();
    inst[SHARER]->settings.setValue(QStringLiteral("kad/publish"), true);   // the schema's default (MemSettings has none)
    QVERIFY(waitUntil([&] { return sharer->connected() && sharer->contacts() >= N - 2; }, 60000));
    const QString path = makeRandomFile(QDir(inst[SHARER]->dir.path()).filePath(QStringLiteral("Sample Show 01.mkv")), 300000);
    const mx::SharedFile sf = inst[SHARER]->lib.addFile(path);
    QVERIFY(sf.hashes.ed2k.size() == 16);
    plugin->setSharedFiles(inst[SHARER]->lib.sharedFiles());
    mx::PublishInfo i = plugin->publishInfo(sf);
    QCOMPARE(i.state, PublishState::NotPossible);
    QCOMPARE(i.reason, PublishReason::KadFirewalledNoBuddy);
    // a buddy (instance 0; the test makes no TCP link, the node only needs its address)
    sharer->buddyConnected(ipFromString(QStringLiteral("127.0.0.1")), inst[0]->udp());
    QVERIFY2(waitUntil([&] { return sharer->filePublished(sf.hashes.ed2k); }, 120000), qPrintable(sharer->statusText()));
    i = plugin->publishInfo(sf);
    const KadPublishState s = sharer->publishState(sf);
    qInfo("confirmed through the buddy by %d node(s), until %s", i.confirmedBy, qPrintable(i.expires.toString(Qt::ISODate)));
    QCOMPARE(i.state, PublishState::Confirmed);
    QCOMPARE(i.reason, PublishReason::KadViaBuddy);
    QVERIFY(i.confirmedBy >= 1);
    QCOMPARE(i.confirmedBy, s.nodes);
    QCOMPARE(i.since, QDateTime::fromSecsSinceEpoch(s.storedAt));
    QCOMPARE(i.since.secsTo(i.expires), qint64(5 * 3600));
    // the buddy goes: the entry named it, so the file waits for the next one (and says so)
    sharer->buddyLost();
    i = plugin->publishInfo(sf);
    QCOMPARE(i.state, PublishState::Waiting);
    QCOMPARE(i.reason, PublishReason::KadBuddyLost);
    QVERIFY(!plugin->fileOffered(sf));
}

namespace {
// [kad-616] r2: raw eMule ends of a Kad buddy link on loopback. One minute of eMule's clock is `minute` ms here.
struct RawPkt {
    quint8 proto = 0, opcode = 0;
    QByteArray payload;
};

void rawSend(QTcpSocket *s, quint8 proto, quint8 opcode, const QByteArray &payload = QByteArray())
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

// the whole packets in `buf` (packed ones unpacked)
QList<RawPkt> rawTake(QByteArray &buf)
{
    QList<RawPkt> out;
    while (buf.size() >= 6) {
        quint32 len = 0;
        for (int i = 0; i < 4; ++i) len |= quint32(quint8(buf[1 + i])) << (8 * i);
        if (buf.size() < 5 + qsizetype(len)) break;
        RawPkt p;
        p.proto = quint8(buf[0]);
        p.opcode = quint8(buf[5]);
        p.payload = buf.mid(6, qsizetype(len) - 1);
        buf.remove(0, 5 + qsizetype(len));
        if (p.proto == PROT_PACKED) {
            QByteArray z;
            const quint32 big = 16 * 1024 * 1024;
            for (int i = 3; i >= 0; --i) z.append(char((big >> (8 * i)) & 0xff));
            p.payload = qUncompress(z + p.payload);
            p.proto = PROT_EMULE;
        }
        out << p;
    }
    return out;
}

// OP_HELLO (hash length first) or OP_HELLOANSWER as eMule 0.50a writes it: the Kad version in CT_EMULE_MISCOPTIONS2
QByteArray rawHello(bool hello, const QByteArray &userHash, quint16 tcpPort, quint16 kadPort, quint32 clientId)
{
    Writer w;
    if (hello) w.u8(16);
    w.hash16(userHash).u32(clientId).u16(tcpPort);
    TagList tags;
    const quint32 misc1 = (4u << 24) | (4u << 12) | (2u << 8) | 2u;
    const quint32 misc2 = (1u << 10) | (1u << 4) | 8u;   // SX2, large files, Kad version 8
    tags << Tag::makeStr(CT_NAME, QStringLiteral("sample peer"))
         << Tag::makeInt(CT_VERSION, 0x3c)
         << Tag::makeInt(CT_EMULE_UDPPORTS, (quint32(kadPort) << 16) | kadPort)
         << Tag::makeInt(CT_EMULE_MISCOPTIONS1, misc1)
         << Tag::makeInt(CT_EMULE_MISCOPTIONS2, misc2)
         << Tag::makeInt(CT_EMULE_VERSION, 50u << 10);
    writeTagList(w, tags, false);
    w.u32(0).u16(0);
    return w.take();
}

// The open end of a buddy link as MFC eMule 0.50a keeps it (read in the reference, emule-qt 0.8.17, which names the MFC
// lines: client/UpDownClient.cpp:4870-4905 processBuddyPing = MFC ListenSocket.cpp 1401-1418, the note on MFC at
// 4900-4902 and 4992-4996, setLastBuddyPingPongTime 5015-5018, the first value 234 = MFC BaseClient.cpp:166;
// net/ClientReqSocket.cpp:114-153 = MFC ListenSocket.cpp:139-147, reset on send 189 and receive 212; CONNECTION_TIMEOUT
// 40 s utils/Opcodes.h:80):
//  * the client is made when our FINDBUDDY_REQ comes (offered()): its one field F is set to now + 10 minutes;
//  * a ping is answered only if our hello said a Kad version and now > F + 3 minutes; the answer sets F = now + 10
//    minutes. A ping each 10 minutes thus gets one answer in two, one in 20 minutes;
//  * its socket goes after 40 s plus 15 minutes without a byte sent or received.
class MfcBuddy : public QObject {
public:
    explicit MfcBuddy(qint64 minuteMs) : m(minuteMs)
    {
        userHash = md4(QByteArray("kad-616 open sample node"));
        userHash[5] = 0x0e;   // eMule's mark
        userHash[14] = 0x6f;
        clock.start();
        connect(&server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = server.nextPendingConnection()) {
                if (sock && !(attachToKnown && !pending)) { s->abort(); s->deleteLater(); continue; }
                if (sock) pending = s; else sock = s;
                lastIoMs = clock.elapsed();
                connect(s, &QTcpSocket::readyRead, this, [this, s] { if (s == pending) onPending(s); else onRead(s); });
                connect(s, &QTcpSocket::disconnected, this, [this, s] {
                    if (sock == s) sock = nullptr;
                    if (pending == s) pending = nullptr;
                    s->deleteLater();
                });
            }
        });
        check.setInterval(100);
        connect(&check, &QTimer::timeout, this, [this] {
            if (sock && clock.elapsed() - lastIoMs > m * 40 / 60 + 15 * m) { timedOut = true; drop(); }
        });
        check.start();
    }
    // the sockets (children of the server) outlive this object's members: they must not call back into it
    ~MfcBuddy() override
    {
        check.stop();
        for (QTcpSocket *s : server.findChildren<QTcpSocket *>()) s->disconnect(this);
        server.disconnect(this);
    }
    bool listen() { return server.listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return server.serverPort(); }
    bool open() const { return sock && sock->state() == QAbstractSocket::ConnectedState; }
    void offered() { fieldMs = clock.elapsed() + 10 * m; }   // CClientList::IncomingBuddy makes the client
    void drop()
    {
        if (!sock) return;
        QTcpSocket *s = sock;
        sock = nullptr;
        s->abort();
        s->deleteLater();
    }
    void send(quint8 proto, quint8 opcode, const QByteArray &payload = QByteArray())
    {
        if (!sock) return;
        rawSend(sock, proto, opcode, payload);
        lastIoMs = clock.elapsed();
    }
    bool saw(quint8 proto, quint8 opcode)
    {
        for (int i = 0; i < got.size(); ++i)
            if (got[i].proto == proto && got[i].opcode == opcode) { got.removeAt(i); return true; }
        return false;
    }

    const qint64 m;
    QTcpServer server;
    QPointer<QTcpSocket> sock;
    QByteArray userHash;
    const quint16 kadUdpPort = 4672;
    QElapsedTimer clock;
    qint64 fieldMs = 0, lastIoMs = 0;
    quint8 peerKadVersion = 0;
    int pings = 0, pongs = 0;
    QList<qint64> pongAtMs;
    bool timedOut = false;
    QList<RawPkt> got;
    // [review] eMule's ClientList AttachToAlreadyKnown (MFC ClientList.cpp; emule-qt ClientList.cpp:138-205): a second
    // connection whose hello names a client it knows at the same address and port becomes that client's socket, the
    // old socket is dropped (its client pointer cleared first, so the client keeps its buddy state). [kad-616] r3 on by
    // default: no row passes against behaviour eMule never shows
    bool attachToKnown = true;
    // [kad-616] r3 its socket is gone on its side without a word reaching us (a router forgot the mapping): what still
    // comes on it is not read, nothing is answered
    bool deaf = false;
    QPointer<QTcpSocket> pending;
    QByteArray peerHash;
    int replaced = 0;

private:
    void onPending(QTcpSocket *s)
    {
        m_pendBuf += s->readAll();
        const QList<RawPkt> pkts = rawTake(m_pendBuf);
        for (int k = 0; k < pkts.size(); ++k) {
            const RawPkt &p = pkts[k];
            if (s != pending) { got << p; continue; }
            if (p.proto != PROT_EDONKEY || p.opcode != OP_HELLO) continue;
            PeerInfo i;
            if (!PeerConnection::parseHelloPayload(p.payload, false, &i) || i.userHash != peerHash) continue;
            drop();
            sock = s;
            pending = nullptr;
            ++replaced;
            m_buf = m_pendBuf;
            m_pendBuf.clear();
            lastIoMs = clock.elapsed();
            send(PROT_EDONKEY, OP_HELLOANSWER, rawHello(false, userHash, port(), kadUdpPort, ipFromString(QStringLiteral("127.0.0.1"))));
        }
    }
    void onRead(QTcpSocket *s)
    {
        if (s != sock) return;
        if (deaf) { s->readAll(); return; }
        m_buf += s->readAll();
        lastIoMs = clock.elapsed();
        for (const RawPkt &p : rawTake(m_buf)) {
            if (p.proto == PROT_EDONKEY && p.opcode == OP_HELLO) {
                PeerInfo i;
                if (PeerConnection::parseHelloPayload(p.payload, false, &i)) { peerKadVersion = i.kadVersion; peerHash = i.userHash; }
                send(PROT_EDONKEY, OP_HELLOANSWER, rawHello(false, userHash, port(), kadUdpPort, ipFromString(QStringLiteral("127.0.0.1"))));
            } else if (p.proto == PROT_EMULE && p.opcode == OP_BUDDYPING) {
                ++pings;
                const qint64 now = clock.elapsed();
                if (peerKadVersion != 0 && now > fieldMs + 3 * m) {
                    fieldMs = now + 10 * m;
                    send(PROT_EMULE, OP_BUDDYPONG);
                    ++pongs;
                    pongAtMs << now;
                }
            } else {
                got << p;
            }
        }
    }
    QTimer check;
    QByteArray m_buf, m_pendBuf;
};

// The firewalled end as eMule keeps it (emule-qt client/ClientList.cpp:1101-1110 = MFC ClientList.cpp:564-569): a ping
// when the field is due, the field then 10 minutes ahead (first ping 10 minutes after the client was made), a pong sets
// the field the same way (UpDownClient.cpp:4907-4924)
class EmuleFirewalled : public QObject {
public:
    explicit EmuleFirewalled(qint64 minuteMs) : m(minuteMs)
    {
        userHash = md4(QByteArray("kad-616 firewalled sample node"));
        userHash[5] = 0x0e;
        userHash[14] = 0x6f;
        clock.start();
        fieldMs = 10 * m;
        connect(&sock, &QTcpSocket::readyRead, this, [this] {
            m_buf += sock.readAll();
            for (const RawPkt &p : rawTake(m_buf)) {
                if (p.proto == PROT_EMULE && p.opcode == OP_BUDDYPONG) { ++pongs; fieldMs = clock.elapsed() + 10 * m; }
                else got << p;
            }
        });
        tick.setInterval(100);
        connect(&tick, &QTimer::timeout, this, [this] {
            if (!open() || !helloDone || clock.elapsed() < fieldMs) return;
            rawSend(&sock, PROT_EMULE, OP_BUDDYPING);
            ++pings;
            fieldMs = clock.elapsed() + 10 * m;
        });
        tick.start();
    }
    ~EmuleFirewalled() override
    {
        tick.stop();
        sock.disconnect(this);
    }
    bool connectTo(quint16 port)
    {
        sock.connectToHost(QHostAddress::LocalHost, port);
        if (!sock.waitForConnected(5000)) return false;
        rawSend(&sock, PROT_EDONKEY, OP_HELLO, rawHello(true, userHash, 4662, 4672, 1));   // a LowID
        helloDone = waitUntil([&] { return saw(PROT_EDONKEY, OP_HELLOANSWER); }, 5000);
        return helloDone;
    }
    bool open() const { return sock.state() == QAbstractSocket::ConnectedState; }
    bool saw(quint8 proto, quint8 opcode)
    {
        for (int i = 0; i < got.size(); ++i)
            if (got[i].proto == proto && got[i].opcode == opcode) { got.removeAt(i); return true; }
        return false;
    }

    const qint64 m;
    QTcpSocket sock;
    QByteArray userHash;
    QElapsedTimer clock;
    qint64 fieldMs = 0;
    bool helloDone = false;
    int pings = 0, pongs = 0;
    QList<RawPkt> got;

private:
    QTimer tick;
    QByteArray m_buf;
};

constexpr qint64 kMinute = 1000;   // one minute of the buddy link is one second in these tests

struct BuddyTimes {
    BuddyTimes() { KadPlugin::setBuddyTimesForTests(10 * kMinute, 30 * kMinute, 3 * kMinute); }
    ~BuddyTimes() { KadPlugin::setBuddyTimesForTests(10 * 60 * 1000, 30 * 60 * 1000, 3 * 60 * 1000); }
};
} // namespace

// [kad-616] r2 candidate (a): our side lets the buddy link go after 30 minutes without a byte from the buddy, and MFC
// eMule answers only every second of our 10-minute pings. Against that buddy, modelled to the letter (MfcBuddy), the link
// is held for 45 minutes (1 minute = 1 s; r5: was an hour, 15 s of the suite for nothing more: 45 is past our 30 minutes
// and holds two answers): the answers come every 20 minutes, inside our 30, and our pings keep eMule's own 15 minutes
// 40 s open. Then the same buddy takes us back (same address and UDP port): the stored entries count again
// at once, nothing is stored again.
void TstKad::buddyKeptByAnEmuleBuddy()
{
    using mx::PublishReason;
    using mx::PublishState;
    BuddyTimes times;
    QStringList log;   // before the instances: their stop still logs
    std::vector<std::unique_ptr<KadInstance>> inst;
    const int N = 4, SHARER = 2;
    for (int i = 0; i < N; ++i)
        inst.push_back(std::make_unique<KadInstance>(i == SHARER, i == SHARER, i == SHARER ? 3600 : 5, false, true, i != SHARER));
    for (int i = 1; i < N; ++i) inst[size_t(i)]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[0]->udp()), QString());
    inst[0]->kad->addServer(QStringLiteral("127.0.0.1:%1").arg(inst[1]->udp()), QString());
    KadPlugin *plugin = inst[SHARER]->kad.get();
    KadNode *sharer = plugin->node();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    inst[SHARER]->settings.setValue(QStringLiteral("kad/publish"), true);
    QVERIFY(waitUntil([&] { return sharer->connected() && sharer->contacts() >= N - 2; }, 60000));
    const QString path = makeRandomFile(QDir(inst[SHARER]->dir.path()).filePath(QStringLiteral("Sample Show 02.mkv")), 300000);
    const mx::SharedFile sf = inst[SHARER]->lib.addFile(path);
    plugin->setSharedFiles(inst[SHARER]->lib.sharedFiles());

    MfcBuddy mfc(kMinute);
    QVERIFY(mfc.listen());
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    mfc.offered();
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return sharer->hasBuddy() && mfc.open(); }, 10000));
    QVERIFY2(mfc.peerKadVersion != 0, "our hello says no Kad version: eMule would answer no ping");
    QVERIFY2(waitUntil([&] { return sharer->filePublished(sf.hashes.ed2k); }, 120000), qPrintable(sharer->statusText()));
    const KadPublishState stored = sharer->publishState(sf);

    // 45 minutes more
    const int pings0 = mfc.pings;
    QElapsedTimer t;
    t.start();
    bool held = true;
    while (t.elapsed() < 45 * kMinute) {
        QTest::qWait(200);
        if (!sharer->hasBuddy() || !mfc.open()) { held = false; break; }
    }
    QVERIFY2(held, qPrintable(QStringLiteral("the buddy went after %1 minutes (eMule timed out: %2; %3 pings, %4 answers)\n%5")
                                  .arg(t.elapsed() / kMinute).arg(mfc.timedOut).arg(mfc.pings).arg(mfc.pongs).arg(log.join(QLatin1Char('\n')))));
    qInfo("45 minutes more with an MFC buddy: %d pings, %d answered", mfc.pings, mfc.pongs);
    // about one ping in 10 minutes (the Kad tick is 1 s: each ping may come up to a second late)
    QVERIFY2(mfc.pings - pings0 >= 4, qPrintable(QStringLiteral("%1 of %2").arg(mfc.pings - pings0).arg(mfc.pings)));
    QVERIFY2(mfc.pongAtMs.size() >= 2, qPrintable(QString::number(mfc.pongAtMs.size())));   // the gaps are checked below
    QVERIFY2(qAbs(2 * mfc.pongs - mfc.pings) <= 1, qPrintable(QStringLiteral("%1 of %2").arg(mfc.pongs).arg(mfc.pings)));   // one in two
    for (int i = 1; i < mfc.pongAtMs.size(); ++i) {   // 20 minutes apart
        const qint64 gap = mfc.pongAtMs[i] - mfc.pongAtMs[i - 1];
        QVERIFY2(gap >= 19 * kMinute && gap <= 23 * kMinute, qPrintable(QString::number(gap)));
    }
    QVERIFY(!mfc.timedOut);
    QCOMPARE(sharer->counters().buddiesLost, quint64(0));
    QVERIFY(sharer->filePublished(sf.hashes.ed2k));

    // the buddy goes (its link breaks); the same node takes us back: same address, same UDP port
    mfc.drop();
    QVERIFY(waitUntil([&] { return !sharer->hasBuddy(); }, 10000));
    mx::PublishInfo i = plugin->publishInfo(sf);
    QCOMPARE(i.state, PublishState::Waiting);
    QCOMPARE(i.reason, PublishReason::KadBuddyLost);
    const quint64 storesBefore = sharer->counters().storesDone;
    mfc.offered();
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return sharer->hasBuddy() && mfc.open(); }, 10000));
    i = plugin->publishInfo(sf);
    QCOMPARE(i.state, PublishState::Confirmed);
    QCOMPARE(i.reason, PublishReason::KadViaBuddy);
    QCOMPARE(i.since, QDateTime::fromSecsSinceEpoch(stored.storedAt));   // the entry stored the first time
    QTest::qWait(5000);
    QCOMPARE(sharer->counters().storesDone, storesBefore);   // and nothing stored again
    QCOMPARE(sharer->publishState(sf).storedAt, stored.storedAt);
    // stopped before the temporary folders go: the server list is written by the disk writer's thread at the stop
    for (auto &k : inst) k->kad->stop();
    QTest::qWait(500);
}

// [kad-616] r2 candidate (b): the buddy also downloads from us on the buddy link (it is an eMule client like any other:
// it asks on the connection it has). The upload side closed that connection when the slot went quiet ("no requests",
// ed2k_upload.cpp): the buddy went with it. r3: a client that asks on a new connection has given the old one up, and
// with it the buddy relation (eMule keeps one socket per client: UpDownClient.cpp tryToConnect uses the one it has,
// and the loss of its socket ends its buddy state, UpDownClient.cpp disconnected). The row models the case our side
// cannot see on its own: its old socket went without a word reaching us. The old link is closed and the buddy counts
// as lost at once (r2 kept it: the node held a buddy that no longer relayed, up to 30 minutes).
void TstKad::buddyLinkKeptThroughAnUpload_data()
{
    QTest::addColumn<bool>("secondConnection");
    QTest::newRow("slot given back: no requests") << false;
    QTest::newRow("client gave the link up and asked on a new connection") << true;
}

void TstKad::buddyLinkKeptThroughAnUpload()
{
    QFETCH(bool, secondConnection);
    BuddyTimes times;
    UploadManager::setNoRequestTimesForTests(secondConnection ? 45000 : 1500, 3000);
    auto restore = qScopeGuard([] { UploadManager::setNoRequestTimesForTests(45000, 90000); });
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    KadNode *node = plugin->node();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 03.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    MfcBuddy mfc(kMinute);
    QVERIFY(mfc.listen());
    mfc.offered();
    QVERIFY(plugin->kadRequestBuddy(ipFromString(QStringLiteral("127.0.0.1")), mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return node->hasBuddy() && mfc.open(); }, 10000));
    Writer q;
    q.hash16(sf.hashes.ed2k);
    mfc.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY2(waitUntil([&] { return mfc.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000), qPrintable(log.join(QLatin1Char('\n'))));
    QByteArray secondBuf;
    QList<RawPkt> secondGot;
    QTcpSocket second;
    if (secondConnection) {
        // its old socket is gone on its side (nothing more is read or answered there); it asks again on a new connection
        mfc.deaf = true;
        connect(&second, &QTcpSocket::readyRead, this, [&] { secondGot << rawTake(secondBuf += second.readAll()); });
        second.connectToHost(QHostAddress::LocalHost, a.core->tcpPort());
        QVERIFY(second.waitForConnected(5000));
        rawSend(&second, PROT_EDONKEY, OP_HELLO, rawHello(true, mfc.userHash, mfc.port(), mfc.kadUdpPort, ipFromString(QStringLiteral("127.0.0.1"))));
        QVERIFY(waitUntil([&] { for (const RawPkt &p : secondGot) if (p.opcode == OP_HELLOANSWER) return true; return false; }, 5000));
        rawSend(&second, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
        // the session moves to the new connection, the old link is closed, the buddy is lost (and looked for again)
        QVERIFY2(waitUntil([&] { for (const RawPkt &p : secondGot) if (p.opcode == OP_ACCEPTUPLOADREQ) return true; return false; }, 10000),
                 qPrintable(log.join(QLatin1Char('\n'))));
        QVERIFY2(waitUntil([&] { return !node->hasBuddy(); }, 3000),
                 qPrintable(QStringLiteral("the abandoned link is still our buddy\n%1").arg(log.join(QLatin1Char('\n')))));
        QCOMPARE(node->counters().buddiesLost, quint64(1));
        QVERIFY(log.join(QLatin1Char('\n')).contains(QStringLiteral("buddy connection closed: the buddy connected to us again on a new connection")));
        return;
    } else {
        // it asks for nothing: the slot is given back
        QVERIFY2(waitUntil([&] { return mfc.saw(PROT_EDONKEY, OP_OUTOFPARTREQS); }, 6000), qPrintable(log.join(QLatin1Char('\n'))));
    }
    QTest::qWait(2500);
    QVERIFY2(mfc.open() && node->hasBuddy(), qPrintable(QStringLiteral("the buddy link went with the upload\n%1").arg(log.join(QLatin1Char('\n')))));
    QCOMPARE(node->counters().buddiesLost, quint64(0));
    // and keeps working: the next ping is answered by eMule's rule (10 minutes after the link: too early; 20: answered)
    QVERIFY(waitUntil([&] { return mfc.pongs >= 1; }, 25 * kMinute));
    QVERIFY(mfc.open() && node->hasBuddy());
}

// [kad-616] r2 the mirror: OctoMX open, the buddy of a firewalled eMule. Its 10-minute pings are each answered (ours wait
// 3 minutes between answers, not eMule's 13 after the last), the link is held for half an hour, and an upload to that node on
// the link does not end it either.
void TstKad::servedBuddyLinkKept()
{
    BuddyTimes times;
    UploadManager::setNoRequestTimesForTests(1500, 3000);
    auto restore = qScopeGuard([] { UploadManager::setNoRequestTimesForTests(45000, 90000); });
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 04.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    EmuleFirewalled fw(kMinute);
    QVERIFY(plugin->kadIncomingBuddy(ipFromString(QStringLiteral("127.0.0.1")), 4662, fw.userHash));   // its FINDBUDDY_REQ
    QVERIFY(fw.connectTo(a.core->tcpPort()));
    QVERIFY(waitUntil([&] { return plugin->kadHasServedBuddy(); }, 5000));
    QElapsedTimer t;
    t.start();
    bool held = true;
    while (t.elapsed() < 33 * kMinute) {
        QTest::qWait(200);
        if (!plugin->kadHasServedBuddy() || !fw.open()) { held = false; break; }
    }
    QVERIFY2(held, qPrintable(QStringLiteral("the served link went after %1 minutes\n%2").arg(t.elapsed() / kMinute).arg(log.join(QLatin1Char('\n')))));
    qInfo("half an hour as the buddy of an eMule: %d pings, %d answered", fw.pings, fw.pongs);
    QCOMPARE(fw.pings, 3);
    QCOMPARE(fw.pongs, fw.pings);   // every one
    // it downloads from us on the link and then asks for nothing: the slot is given back, the link stays
    Writer q;
    q.hash16(sf.hashes.ed2k);
    rawSend(&fw.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY2(waitUntil([&] { return fw.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000), qPrintable(log.join(QLatin1Char('\n'))));
    QVERIFY2(waitUntil([&] { return fw.saw(PROT_EDONKEY, OP_OUTOFPARTREQS); }, 6000), qPrintable(log.join(QLatin1Char('\n'))));
    QTest::qWait(2500);
    QVERIFY2(fw.open() && plugin->kadHasServedBuddy(), qPrintable(QStringLiteral("the served link went with the upload\n%1").arg(log.join(QLatin1Char('\n')))));
}

// [kad-616] r2 the share of time with the files on Kad when the buddy is not dropped: the network and library of
// buddyComesAndGoesLargeLibrary (1,200 files, 15 % of the nodes gone, the default pace: r5 one store start a second
// while many are due), one buddy from minute 20 held for six hours. All files are stored in the first 25 minutes or so
// (40 at one start each 2 s), the 5 hour entries are stored again before they end, and nothing falls back while the
// buddy is held. (With a buddy held 33 minutes and the next 50 minutes later, the average over a cycle is about 330
// files, 200 at the old pace: buddyComesAndGoesLargeLibrary.)
void TstKad::buddyHeldForHoursLargeLibrary()
{
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 120; ++i)
        addSimNode(net, nodes, QStringLiteral("10.43.%1.1").arg(i), KadId::fromHash(md4("churn " + QByteArray::number(i))), helperConfig(true, true));
    KadConfig fwCfg = helperConfig(true, true);
    fwCfg.firewallChecks = true;
    fwCfg.maxPacketsPerSec = KadConfig().maxPacketsPerSec;
    fwCfg.buddies = false;
    SimNode *fwHost = addSimNode(net, nodes, QStringLiteral("10.30.10.1"), KadId::fromHash(md4(QByteArray("churn firewalled"))), fwCfg);
    KadNode *fw = fwHost->node.get();
    QVERIFY(bootSim(net, nodes));
    for (int i = 100; i < 118; ++i) net.offline.insert(nodes[size_t(i)]->ip);
    static const char *const words[] = {"sample", "show", "river", "stone", "harbor", "lantern", "meadow", "orbit", "canyon", "willow",
                                        "copper", "violet", "summit", "falcon", "garden", "marble", "thunder", "island", "cedar", "comet"};
    QList<mx::SharedFile> files;
    for (int i = 0; i < 1200; ++i)
        files << sampleFile(QStringLiteral("%1 %2 %3 episode%4.mkv").arg(QLatin1String(words[i % 20]), QLatin1String(words[(i / 20) % 20]),
                                                                          QLatin1String(words[(i / 400) % 20])).arg(i), i);
    fw->setSharedFiles(files);
    const int buddyAt = 20, held = 6 * 60;
    qint64 sum = 0, minutes = 0;
    int prev = 0, fullAt = -1;
    QStringList row;
    for (int m = 1; m <= buddyAt + held; ++m) {
        if (m == buddyAt) fw->buddyConnected(nodes[0]->ip, nodes[0]->port);
        net.run(60);
        const int pub = fw->publishedFileCount();
        if (m < buddyAt) { QCOMPARE(pub, 0); continue; }
        QVERIFY2(fw->hasBuddy() && pub >= prev, qPrintable(QStringLiteral("minute %1: %2 published, %3 a minute before").arg(m).arg(pub).arg(prev)));
        prev = pub;
        if (fullAt < 0 && pub >= 1200 * 95 / 100) fullAt = m - buddyAt;
        sum += pub;
        ++minutes;
        if (m % 20 == 0) row << QStringLiteral("%1:%2").arg(m).arg(pub);
    }
    const qint64 avg = sum / minutes;
    qInfo("one buddy held six hours (minute:files): %s", qPrintable(row.join(QLatin1Char(' '))));
    qInfo("95 %% of the files on Kad %d minutes after the buddy came; over the six hours %lld files on average (%lld %%), at the end %d",
          fullAt, avg, avg * 100 / 1200, prev);
    // r5 at the faster pace: 95 % after 20 minutes and 97 % on average (one start each 2 s: 38 and 94 %; limits 60 and 85)
    QVERIFY2(fullAt > 0 && fullAt <= 30, qPrintable(QString::number(fullAt)));
    QVERIFY2(avg * 100 / 1200 >= 95, qPrintable(QString::number(avg)));
    QVERIFY2(prev >= 1200 * 95 / 100, qPrintable(QString::number(prev)));
}

// [kad-616] review: the buddy is also a source of one of our downloads. Our download side opens a connection of its own
// to it (Ed2kRangeSource::connectNow -> Ed2kCore::connectPeer, which never takes an open connection to the same client),
// and eMule takes a second connection of a client it knows as that client's socket and drops the old one
// (AttachToAlreadyKnown): the buddy link goes, although the buddy only wanted to answer our download.
void TstKad::buddyLinkKeptWhenTheBuddyIsASource()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    KadNode *node = plugin->node();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(kMinute);
    mfc.attachToKnown = true;
    QVERIFY(mfc.listen());
    mfc.offered();
    QVERIFY(plugin->kadRequestBuddy(ipFromString(QStringLiteral("127.0.0.1")), mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return node->hasBuddy() && mfc.open(); }, 10000));
    // a file we download, and the buddy is one of its sources
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 review sample download"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("review-dl"), h, 5000000, s));
    QVERIFY(src);
    src->open();
    // the source talks to the buddy (on whichever connection)
    QVERIFY2(waitUntil([&] { return !mfc.got.isEmpty(); }, 10000), qPrintable(log.join(QLatin1Char('\n'))));
    QTest::qWait(1500);
    qInfo("second connection taken by the buddy: %d", mfc.replaced);
    QVERIFY2(node->hasBuddy() && node->counters().buddiesLost == 0,
             qPrintable(QStringLiteral("the buddy link went when we asked the buddy for a file\n%1").arg(log.join(QLatin1Char('\n')))));
    src->close();
}

// [kad-616] review: a slot given back for "no requests" on the kept link. Before kad-616 the link was closed and a LowID
// client (the node we are the buddy of is one) got no slot until it asked again; now the link stays, process() finds the
// client connected and starts a session on it again after each hold, without a new ask (until kPurgeQueueMs, 1 hour)
void TstKad::servedBuddyLinkSlotNotGivenAgainUnasked()
{
    BuddyTimes times;
    UploadManager::setNoRequestTimesForTests(1500, 3000);
    auto restore = qScopeGuard([] { UploadManager::setNoRequestTimesForTests(45000, 90000); });
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 05.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    EmuleFirewalled fw(kMinute);
    QVERIFY(plugin->kadIncomingBuddy(ipFromString(QStringLiteral("127.0.0.1")), 4662, fw.userHash));
    QVERIFY(fw.connectTo(a.core->tcpPort()));
    QVERIFY(waitUntil([&] { return plugin->kadHasServedBuddy(); }, 5000));
    Writer q;
    q.hash16(sf.hashes.ed2k);
    rawSend(&fw.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return fw.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    QVERIFY(waitUntil([&] { return fw.saw(PROT_EDONKEY, OP_OUTOFPARTREQS); }, 6000));
    int accepts = 0;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 15000) {
        QTest::qWait(100);
        while (fw.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ)) ++accepts;
    }
    qInfo("slots given again in 15 s without a new ask: %d", accepts);
    QCOMPARE(accepts, 0);
}

// [kad-616] r3 (T4): the queue is full when the buddy asks on the buddy link. The refusal closed the connection; it
// must not close the buddy link
void TstKad::buddyLinkKeptOnAFullQueue()
{
    BuddyTimes times;
    UploadManager::setMaxQueueForTests(0);
    auto restore = qScopeGuard([] { UploadManager::setMaxQueueForTests(1000); });
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    a.settings.setValue(QStringLiteral("ed2k/uploadSlots"), 1);
    KadPlugin *plugin = a.kad.get();
    KadNode *node = plugin->node();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 06.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    MfcBuddy mfc(kMinute);
    QVERIFY(mfc.listen());
    mfc.offered();
    QVERIFY(plugin->kadRequestBuddy(ipFromString(QStringLiteral("127.0.0.1")), mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return node->hasBuddy() && mfc.open(); }, 10000));
    Writer q;
    q.hash16(sf.hashes.ed2k);
    mfc.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QTest::qWait(2500);
    QVERIFY(!mfc.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ));   // no slot, no queue place
    QVERIFY2(mfc.open() && node->hasBuddy(), qPrintable(QStringLiteral("a full queue closed the buddy link\n%1").arg(log.join(QLatin1Char('\n')))));
    QCOMPARE(node->counters().buddiesLost, quint64(0));
}

// [kad-616] r3 (T4): with the production times (a 30 minute link) a transfer on the buddy link leaves its timeout alone:
// 30 minutes while the slot runs (not the slot's 2) and after it was given back (not the plain 45 s)
void TstKad::keptLinkTimeoutsWithProductionTimes()
{
    UploadManager::setNoRequestTimesForTests(1500, 3000);
    auto restore = qScopeGuard([] { UploadManager::setNoRequestTimesForTests(45000, 90000); });
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    KadNode *node = plugin->node();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 07.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    MfcBuddy mfc(60 * 1000);
    QVERIFY(mfc.listen());
    mfc.offered();
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return node->hasBuddy() && mfc.open(); }, 10000));
    PeerConnection *link = a.core->connectedPeer(mfc.userHash, lo, mfc.port());
    QVERIFY(link && link->keptOpen());
    const qint64 thirty = 30 * 60 * 1000;
    QCOMPARE(link->conn()->idleTimeoutMs(), thirty);
    Writer q;
    q.hash16(sf.hashes.ed2k);
    mfc.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return mfc.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    QCOMPARE(link->conn()->idleTimeoutMs(), thirty);   // UploadManager::startSession asked for 2 minutes
    QVERIFY(waitUntil([&] { return mfc.saw(PROT_EDONKEY, OP_OUTOFPARTREQS); }, 6000));
    QTest::qWait(200);
    QVERIFY(mfc.open() && node->hasBuddy());
    QCOMPARE(link->conn()->idleTimeoutMs(), thirty);   // UploadManager::endSession asked for 45 s
}

// [kad-616] r3 (C1, the served side): the firewalled eMule we serve gave our link up without a word reaching us and asks
// for a buddy again. It was turned away while our side of the old link looked open (kadIncomingBuddy: we serve one
// already); now the old link goes, the node is taken again, and its new connection is the link it pings on.
void TstKad::servedNodeTakenBackWhenItAsksAgain()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    EmuleFirewalled fw(kMinute);
    QVERIFY(plugin->kadIncomingBuddy(lo, 4662, fw.userHash));
    QVERIFY(fw.connectTo(a.core->tcpPort()));
    QVERIFY(waitUntil([&] { return plugin->kadHasServedBuddy(); }, 5000));
    fw.helloDone = false;   // its socket is gone on its side: no more pings there
    // r4: one ping interval and a fifth without a word on the link (a request alone does not end a link that pings)
    QTest::qWait(13 * kMinute);
    // its FINDBUDDY_REQ again (KadNode::onFindBuddyReq asks the plugin)
    QVERIFY2(plugin->kadIncomingBuddy(lo, 4662, fw.userHash), qPrintable(log.join(QLatin1Char('\n'))));
    QVERIFY(waitUntil([&] { return !fw.open(); }, 3000));   // our side of the old link went
    EmuleFirewalled again(kMinute);   // the same node (same user hash), a new connection
    QVERIFY(again.connectTo(a.core->tcpPort()));
    QVERIFY(waitUntil([&] { return plugin->kadHasServedBuddy(); }, 5000));
    QVERIFY(waitUntil([&] { return again.pongs >= 1; }, 13 * kMinute));   // its ping on the new link is answered
    // somebody else's request is still turned away while we serve it
    QVERIFY(!plugin->kadIncomingBuddy(lo, 4662, md4(QByteArray("kad-616 another firewalled node"))));
}

// [kad-616] r3 (F3): the node we are to serve is expected by its user hash AND its address (the FINDBUDDY_REQ's sender).
// Any connection showing the hash became the served buddy (and is spared the upload's closes)
void TstKad::servedBuddyNeedsItsAddress()
{
    BuddyTimes times;
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    EmuleFirewalled other(kMinute);
    QVERIFY(plugin->kadIncomingBuddy(ipFromString(QStringLiteral("192.0.2.7")), 4662, other.userHash));   // asked from elsewhere
    QVERIFY(other.connectTo(a.core->tcpPort()));   // the hash, from 127.0.0.1
    QTest::qWait(1000);
    QVERIFY2(!plugin->kadHasServedBuddy(), "a connection from another address became the served buddy");
    // from the address that asked
    QVERIFY(plugin->kadIncomingBuddy(ipFromString(QStringLiteral("127.0.0.1")), 4662, other.userHash));
    EmuleFirewalled right(kMinute);
    QVERIFY(right.connectTo(a.core->tcpPort()));
    QVERIFY(waitUntil([&] { return plugin->kadHasServedBuddy(); }, 5000));
}

// [kad-616] r3 (F2): "the buddy was lost" whatever else holds the node back (here: not connected to Kad, where the
// node's own reason is NotConnected), and not after a restart (a new session has lost no buddy)
void TstKad::publishInfoBuddyLostAcrossStates()
{
    using mx::PublishReason;
    using mx::PublishState;
    KadInstance a(true, true, 3600, false, true, false);
    a.settings.setValue(QStringLiteral("kad/publish"), true);
    KadPlugin *plugin = a.kad.get();
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 08.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    KadNode *node = plugin->node();
    QVERIFY(!node->connected());
    mx::PublishInfo i = plugin->publishInfo(sf);
    QCOMPARE(i.state, PublishState::NotPossible);
    QCOMPARE(i.reason, PublishReason::KadFirewalledNoBuddy);
    node->buddyConnected(ipFromString(QStringLiteral("127.0.0.1")), 4672);
    node->buddyLost();
    i = plugin->publishInfo(sf);
    QCOMPARE(i.state, PublishState::Waiting);
    QCOMPARE(i.reason, PublishReason::KadBuddyLost);
    plugin->stop();
    plugin->start();
    QVERIFY(plugin->node()->running());
    i = plugin->publishInfo(sf);
    QCOMPARE(i.state, PublishState::NotPossible);
    QCOMPARE(i.reason, PublishReason::KadFirewalledNoBuddy);
}

// [kad-616] r3 (F4): reachable for TCP, the node needs no buddy: the link is let go, as eMule does
void TstKad::buddyLetGoWhenReachable()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600, false, true, false);   // no checks, not forced: open
    KadPlugin *plugin = a.kad.get();
    KadNode *node = plugin->node();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    QVERIFY(!node->firewalled());
    MfcBuddy mfc(kMinute);
    QVERIFY(mfc.listen());
    mfc.offered();
    QVERIFY(plugin->kadRequestBuddy(ipFromString(QStringLiteral("127.0.0.1")), mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY2(waitUntil([&] { return node->counters().buddiesFound == 1 && !node->hasBuddy() && !mfc.open(); }, 5000),
             qPrintable(log.join(QLatin1Char('\n'))));
    QVERIFY(log.join(QLatin1Char('\n')).contains(QStringLiteral("buddy connection closed: buddy no longer needed")));
}

// [kad-616] r3 (C2): a node asks us to check its TCP port, or is picked as our UDP tester, while it is our buddy. A
// connection of ours for that replaced the buddy link on its side (eMule's AttachToAlreadyKnown) and was closed when
// the check was done: the buddy went. eMule refuses both for a client it is connected with (ClientList.cpp RequestTCP,
// DoRequestFirewallCheckUDP)
void TstKad::buddyNotFirewallCheckedOnASecondConnection()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    KadNode *node = plugin->node();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(kMinute);
    QVERIFY(mfc.listen());
    mfc.offered();
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return node->hasBuddy() && mfc.open(); }, 10000));
    QVERIFY(!plugin->kadTcpFirewallCheck(lo, mfc.port(), mfc.userHash, 0));
    QVERIFY(!plugin->kadUdpFirewallCheck(lo, mfc.port(), 4672, 4672, 0x1234));
    QTest::qWait(1500);
    QCOMPARE(mfc.replaced, 0);
    QVERIFY2(node->hasBuddy() && mfc.open() && node->counters().buddiesLost == 0,
             qPrintable(QStringLiteral("a firewall check took the buddy link\n%1").arg(log.join(QLatin1Char('\n')))));
}

// [kad-616] r3 (C1): our buddy, or the node we serve, connects to us again on a new connection, without an upload on
// the old link. eMule connects only when it holds no socket to us and the loss of its socket ended its buddy state:
// the old link is closed at once (r2 and 6.15 kept it until 30 minutes of silence: the buddy named in our entries no
// longer relayed, and the served node asking again was turned away)
void TstKad::buddyGivenUpWhenItConnectsAgain()
{
    BuddyTimes times;
    QStringList log;   // before the instances: their stop still logs
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    {   // our buddy
        KadInstance a(true, true, 3600, false, true, false);
        KadPlugin *plugin = a.kad.get();
        KadNode *node = plugin->node();
        connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
        MfcBuddy mfc(kMinute);
        QVERIFY(mfc.listen());
        mfc.offered();
        QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
        QVERIFY(waitUntil([&] { return node->hasBuddy() && mfc.open(); }, 10000));
        mfc.deaf = true;   // its socket went on its side; nothing of it reached us
        QTcpSocket again;
        QByteArray buf;
        QList<RawPkt> got;
        connect(&again, &QTcpSocket::readyRead, this, [&] { got << rawTake(buf += again.readAll()); });
        again.connectToHost(QHostAddress::LocalHost, a.core->tcpPort());
        QVERIFY(again.waitForConnected(5000));
        rawSend(&again, PROT_EDONKEY, OP_HELLO, rawHello(true, mfc.userHash, mfc.port(), mfc.kadUdpPort, lo));
        QVERIFY2(waitUntil([&] { return !node->hasBuddy(); }, 3000),
                 qPrintable(QStringLiteral("the given up link is still our buddy\n%1").arg(log.join(QLatin1Char('\n')))));
        QCOMPARE(node->counters().buddiesLost, quint64(1));
        QVERIFY(log.join(QLatin1Char('\n')).contains(QStringLiteral("buddy connection closed: the buddy connected to us again on a new connection")));
        QVERIFY(again.state() == QAbstractSocket::ConnectedState);   // the new connection is an ordinary one
        plugin->stop();
        QTest::qWait(300);
    }
    {   // the node we serve
        KadInstance a(false, false, 3600);
        KadPlugin *plugin = a.kad.get();
        connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
        EmuleFirewalled fw(kMinute);
        QVERIFY(plugin->kadIncomingBuddy(lo, 4662, fw.userHash));
        QVERIFY(fw.connectTo(a.core->tcpPort()));
        QVERIFY(waitUntil([&] { return plugin->kadHasServedBuddy(); }, 5000));
        fw.helloDone = false;   // gone on its side
        EmuleFirewalled again(kMinute);   // the same node, a new connection
        QVERIFY(again.connectTo(a.core->tcpPort()));
        QVERIFY2(waitUntil([&] { return !plugin->kadHasServedBuddy() && !fw.open(); }, 3000), qPrintable(log.join(QLatin1Char('\n'))));
        // it looks for a buddy again (eMule: ClientList.cpp setBuddy re-arms the search) and is taken on its next connection
        QVERIFY(plugin->kadIncomingBuddy(lo, 4662, again.userHash));
        EmuleFirewalled third(kMinute);
        QVERIFY(third.connectTo(a.core->tcpPort()));
        QVERIFY(waitUntil([&] { return plugin->kadHasServedBuddy(); }, 5000));
        plugin->stop();
        QTest::qWait(300);
    }
}

// [kad-616] review r3: a download source now takes the open connection of its client (Ed2kCore::connectedPeer), also
// one that carries an upload to that client. The upload side still closes such a connection on its own account ("no
// requests" here; also "the client asked on a new connection" and "upload queue full") without looking at the download
// on it: our download from that client goes with it. releaseConnection has the mirror rule (it leaves a connection with
// an upload open).
void TstKad::sharedConnectionNotClosedUnderOurDownload()
{
    UploadManager::setNoRequestTimesForTests(1500, 3000);
    auto restore = qScopeGuard([] { UploadManager::setNoRequestTimesForTests(45000, 90000); });
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 09.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    EmuleFirewalled r(kMinute);   // an ordinary client: connects to us and downloads
    QVERIFY(r.connectTo(a.core->tcpPort()));
    Writer q;
    q.hash16(sf.hashes.ed2k);
    rawSend(&r.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return r.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    // we download a file from the same client: the source takes that connection
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 review r3 sample download"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:4662?uid=%1&crypt=0").arg(toHex(r.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("review-dl-r3"), h, 5000000, s));
    QVERIFY(src);
    src->open();
    QVERIFY2(waitUntil([&] { return r.saw(PROT_EMULE, OP_MULTIPACKET) || r.saw(PROT_EDONKEY, OP_REQUESTFILENAME); }, 5000),
             "the source did not ask on the client's connection");
    // the client's slot asks for nothing: given back; the connection carries our download and stays
    QVERIFY(waitUntil([&] { return r.saw(PROT_EDONKEY, OP_OUTOFPARTREQS); }, 6000));
    QTest::qWait(2500);
    QVERIFY2(r.open(), qPrintable(QStringLiteral("the upload side closed the connection our download runs on\n%1").arg(log.join(QLatin1Char('\n')))));
    src->close();
}

// [kad-616] review r3: the buddy is a source of two of our downloads. The first source takes the buddy link; the second
// finds it with a download sink (connectedPeer's caller wants none) and opens a connection of its own, which an eMule
// buddy takes as the new socket of that client (AttachToAlreadyKnown): the buddy link goes.
void TstKad::buddyLinkKeptWhenTheBuddyHasTwoOfOurFiles()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    KadNode *node = plugin->node();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(kMinute);
    QVERIFY(mfc.listen());
    mfc.offered();
    QVERIFY(plugin->kadRequestBuddy(ipFromString(QStringLiteral("127.0.0.1")), mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return node->hasBuddy() && mfc.open(); }, 10000));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
    std::vector<std::unique_ptr<mx::RangeSource>> srcs;
    for (int k = 0; k < 2; ++k) {
        mx::FileHashes h;
        h.ed2k = md4(QByteArray("kad-616 review r3 download ") + QByteArray::number(k));
        srcs.emplace_back(plugin->openSource(QStringLiteral("review-dl-%1").arg(k), h, 5000000, s));
        QVERIFY(srcs.back());
        srcs.back()->open();
    }
    QVERIFY(waitUntil([&] { return !mfc.got.isEmpty(); }, 10000));
    QTest::qWait(1500);
    qInfo("second connection taken by the buddy: %d", mfc.replaced);
    QVERIFY2(node->hasBuddy() && node->counters().buddiesLost == 0,
             qPrintable(QStringLiteral("the buddy link went with our second download from the buddy\n%1").arg(log.join(QLatin1Char('\n')))));
    for (auto &x : srcs) x->close();
}

// [kad-616] review r3: kadIncomingBuddy now closes the served link when a FINDBUDDY_REQ names the served node's user hash
// from its address. A UDP datagram proves neither (KadNode::onFindBuddyReq takes it without a valid key; the hash is in
// the node's hellos and source entries): one forged datagram ends a link that is alive and pinging.
void TstKad::liveServedLinkKeptOnAFindBuddyRequest()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    EmuleFirewalled fw(kMinute);
    QVERIFY(plugin->kadIncomingBuddy(lo, 4662, fw.userHash));
    QVERIFY(fw.connectTo(a.core->tcpPort()));
    QVERIFY(waitUntil([&] { return plugin->kadHasServedBuddy(); }, 5000));
    QVERIFY(waitUntil([&] { return fw.pongs >= 1; }, 13 * kMinute));   // alive: its ping was just answered
    plugin->kadIncomingBuddy(lo, 4662, fw.userHash);   // a FINDBUDDY_REQ with its hash and address, not from it
    QTest::qWait(1000);
    QVERIFY2(fw.open() && plugin->kadHasServedBuddy(), qPrintable(QStringLiteral("a live served link was ended by one datagram\n%1").arg(log.join(QLatin1Char('\n')))));
}

namespace {
// a source asked that client for this file (the first packet of a file request names the file first)
bool askedFor(const QList<RawPkt> &got, const QByteArray &hash)
{
    for (const RawPkt &p : got)
        if (((p.proto == PROT_EMULE && p.opcode == OP_MULTIPACKET) || (p.proto == PROT_EDONKEY && p.opcode == OP_REQUESTFILENAME))
            && p.payload.left(16) == hash)
            return true;
    return false;
}

// answers a source's requests for this file as an eMule that queues us: the name (a file under one part is complete
// with it), then a queue rank for the upload request. *seen: the packets of m.got already looked at (the list stays)
void queueUsFor(MfcBuddy &m, const QByteArray &hash, int *seen)
{
    for (; *seen < m.got.size(); ++*seen) {
        const RawPkt p = m.got[*seen];
        const bool ask = (p.proto == PROT_EMULE && p.opcode == OP_MULTIPACKET) || (p.proto == PROT_EDONKEY && p.opcode == OP_REQUESTFILENAME);
        const bool start = p.proto == PROT_EDONKEY && p.opcode == OP_STARTUPLOADREQ;
        if ((!ask && !start) || p.payload.left(16) != hash) continue;
        Writer w;
        if (ask) {
            w.hash16(hash).str16(QStringLiteral("Sample Show 11.mkv"));
            m.send(PROT_EDONKEY, OP_REQFILENAMEANSWER, w.data());
        } else {
            w.u16(3).u32(0).u32(0).u16(0);
            m.send(PROT_EMULE, OP_QUEUERANKING, w.data());
        }
    }
}

// a firewalled node with the MFC buddy linked, the buddy a source of two of our files
struct TwoFilesFromTheBuddy {
    QStringList log;   // before the instance: its stop still logs
    KadInstance a{true, true, 3600, false, true, false};
    MfcBuddy mfc{kMinute};
    QByteArray hash[2];
    std::unique_ptr<mx::RangeSource> src[2];
    bool linkUp()
    {
        if (!mfc.listen()) return false;
        mfc.offered();
        if (!a.kad->kadRequestBuddy(ipFromString(QStringLiteral("127.0.0.1")), mfc.port(), mfc.kadUdpPort, mfc.userHash, 0)) return false;
        return waitUntil([&] { return a.kad->node()->hasBuddy() && mfc.open(); }, 10000);
    }
    void open(int k)
    {
        mx::SearchSource s;
        s.net = mx::Net::Kad;
        s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
        hash[k] = md4(QByteArray("kad-616 r4 download ") + QByteArray::number(k));
        mx::FileHashes h;
        h.ed2k = hash[k];
        src[k].reset(a.kad->openSource(QStringLiteral("r4-dl-%1").arg(k), h, 5000000, s));
        src[k]->open();
    }
    bool buddyKept() const { return a.kad->node()->hasBuddy() && a.kad->node()->counters().buddiesLost == 0 && mfc.replaced == 0; }
    ~TwoFilesFromTheBuddy()
    {
        for (auto &s : src) if (s) s->close();
        a.kad->stop();
        QTest::qWait(300);
    }
};
} // namespace

// [kad-616] r4 (F1) the second of two sources of the buddy waits for the buddy link and gets its turn on it: when the
// first one ends (done, paused or removed: the engine closes it), when the first one only waits in the buddy's queue
// (it gives the connection up), and when the link closes (a connection of its own then, as usual)
void TstKad::secondSourceGetsItsTurn_data()
{
    QTest::addColumn<QString>("ending");
    QTest::newRow("first source closed") << QStringLiteral("closed");
    QTest::newRow("first source queued by the buddy") << QStringLiteral("queued");
    QTest::newRow("the link closes") << QStringLiteral("link");
}

void TstKad::secondSourceGetsItsTurn()
{
    QFETCH(QString, ending);
    BuddyTimes times;
    TwoFilesFromTheBuddy t;
    connect(t.a.kad.get(), &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { t.log << l; });
    connect(t.a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { t.log << l; });
    QVERIFY(t.linkUp());
    t.open(0);
    QVERIFY(waitUntil([&] { return askedFor(t.mfc.got, t.hash[0]); }, 5000));
    t.open(1);
    QTest::qWait(3000);   // a tick and more: it waits, it does not connect
    QVERIFY2(!askedFor(t.mfc.got, t.hash[1]) && t.buddyKept(), qPrintable(t.log.join(QLatin1Char('\n'))));
    if (ending == QLatin1String("closed")) {
        // r5: what this row tests is the turn on the same link (by the hand-over or by the next tick, whichever comes
        // first: handOverAloneOnAPlainConnection proves the hand-over); 5 s is more than two ticks, so it cannot pass or
        // fail by the tick's timing
        const QPointer<QTcpSocket> link = t.mfc.sock;
        t.src[0]->close();
        QVERIFY2(waitUntil([&] { return askedFor(t.mfc.got, t.hash[1]); }, 5000), qPrintable(t.log.join(QLatin1Char('\n'))));
        QVERIFY(link && t.mfc.sock == link);
        QVERIFY(t.buddyKept());
    } else if (ending == QLatin1String("queued")) {
        QElapsedTimer w;
        w.start();
        int seen = 0;
        while (w.elapsed() < 6000 && !askedFor(t.mfc.got, t.hash[1])) {
            queueUsFor(t.mfc, t.hash[0], &seen);
            QTest::qWait(100);
        }
        QVERIFY2(askedFor(t.mfc.got, t.hash[1]), qPrintable(t.log.join(QLatin1Char('\n'))));
        QCOMPARE(t.src[0]->state(), mx::RangeSource::Queued);   // it keeps its place, asked again at its re-ask time
        QVERIFY(t.buddyKept());
    } else {
        t.mfc.attachToKnown = false;
        t.mfc.drop();   // the link closes (the buddy goes with it)
        QVERIFY2(waitUntil([&] { return t.mfc.open() && askedFor(t.mfc.got, t.hash[1]); }, 8000), qPrintable(t.log.join(QLatin1Char('\n'))));
    }
}

// [kad-616] r4 (F4) a source takes the connection of a client that downloads from us: the upload's 2 minute timeout
// stays (peerReady set 45 s)
void TstKad::uploadTimeoutKeptUnderASource()
{
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 12.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    EmuleFirewalled r(kMinute);
    QVERIFY(r.connectTo(a.core->tcpPort()));
    Writer q;
    q.hash16(sf.hashes.ed2k);
    rawSend(&r.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return r.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    PeerConnection *pc = a.core->connectedPeer(r.userHash, ipFromString(QStringLiteral("127.0.0.1")), 4662);
    QVERIFY(pc && pc->uploadRole);
    QCOMPARE(pc->conn()->idleTimeoutMs(), qint64(120000));
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 r4 sample download 12"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:4662?uid=%1&crypt=0").arg(toHex(r.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("r4-dl-12"), h, 5000000, s));
    src->open();
    QVERIFY(waitUntil([&] { return askedFor(r.got, h.ed2k); }, 5000));
    QCOMPARE(pc->conn()->idleTimeoutMs(), qint64(120000));
    src->close();
}

// [kad-616] r4 (F5) a client waits in our upload queue on the connection a source of ours took; the source ends (here:
// removed). The connection stayed only with an upload on it: closed, a LowID client lost its way to a slot. Now it
// stays and ends by the idle timeout of a connection without a transfer (45 s)
void TstKad::queuedClientKeepsTheConnectionAfterOurSource()
{
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    a.settings.setValue(QStringLiteral("ed2k/uploadSlots"), 1);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 13.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    Writer q;
    q.hash16(sf.hashes.ed2k);
    EmuleFirewalled holder(kMinute);   // has the one slot
    holder.userHash = md4(QByteArray("kad-616 r4 slot holder"));
    QVERIFY(holder.connectTo(a.core->tcpPort()));
    rawSend(&holder.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return holder.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    EmuleFirewalled r(kMinute);   // a LowID client: queued
    QVERIFY(r.connectTo(a.core->tcpPort()));
    rawSend(&r.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return r.saw(PROT_EDONKEY, OP_QUEUERANK) || r.saw(PROT_EMULE, OP_QUEUERANKING); }, 5000));
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 r4 sample download 13"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:4662?uid=%1&crypt=0").arg(toHex(r.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("r4-dl-13"), h, 5000000, s));
    src->open();
    QVERIFY(waitUntil([&] { return askedFor(r.got, h.ed2k); }, 5000));
    src->setCloseReason(mx::RangeSource::closeCancelled(), QString());
    src->close();
    QTest::qWait(1000);
    QVERIFY2(r.open(), qPrintable(QStringLiteral("the connection of a queued client was closed with our source\n%1").arg(log.join(QLatin1Char('\n')))));
    PeerConnection *pc = a.core->connectedPeer(r.userHash, ipFromString(QStringLiteral("127.0.0.1")), 4662);
    QVERIFY(pc && !pc->uploadRole && !pc->downloadSink());
    QCOMPARE(pc->conn()->idleTimeoutMs(), qint64(45000));   // the usual rule ends it
}

// [kad-616] r4 (coverage, F6) a queued client whose connection closed while another connection with it is open: its slot
// is offered on that one (UploadManager::peerClosed). A LowID client is not called back: without this it waited until
// it asked again
void TstKad::queuedClientOfferedTheSlotOnItsOtherConnection()
{
    UploadManager::setNoRequestTimesForTests(1500, 3000);
    auto restore = qScopeGuard([] { UploadManager::setNoRequestTimesForTests(45000, 90000); });
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    a.settings.setValue(QStringLiteral("ed2k/uploadSlots"), 1);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 14.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    Writer q;
    q.hash16(sf.hashes.ed2k);
    EmuleFirewalled holder(kMinute);   // has the one slot, asks for nothing: given back after 1.5 s
    holder.userHash = md4(QByteArray("kad-616 r4 slot holder"));
    QVERIFY(holder.connectTo(a.core->tcpPort()));
    rawSend(&holder.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return holder.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    EmuleFirewalled first(kMinute), second(kMinute);   // one LowID client, two connections
    QVERIFY(first.connectTo(a.core->tcpPort()));
    QVERIFY(second.connectTo(a.core->tcpPort()));
    rawSend(&second.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return second.saw(PROT_EDONKEY, OP_QUEUERANK) || second.saw(PROT_EMULE, OP_QUEUERANKING); }, 5000));
    second.sock.abort();   // the connection it asked on goes
    QVERIFY2(waitUntil([&] { return first.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 8000),
             qPrintable(QStringLiteral("no slot on its other connection\n%1").arg(log.join(QLatin1Char('\n')))));
}

// [kad-616] r4 (coverage) the obfuscated connect to a source fails (an eMule that cannot read it hangs up) while the
// client has meanwhile connected to us: the plain retry takes that connection, no second connection to the client
void TstKad::plainRetryTakesTheOpenConnection()
{
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    QTcpServer dumb;   // takes connections, says nothing
    QList<QPointer<QTcpSocket>> taken;
    connect(&dumb, &QTcpServer::newConnection, this, [&] { while (QTcpSocket *s = dumb.nextPendingConnection()) taken << s; });
    QVERIFY(dumb.listen(QHostAddress::LocalHost, 0));
    EmuleFirewalled x(kMinute);
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 r4 sample download 15"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=3").arg(dumb.serverPort()).arg(toHex(x.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("r4-dl-15"), h, 5000000, s));
    src->open();
    QVERIFY(waitUntil([&] { return taken.size() == 1; }, 5000));
    QVERIFY(x.connectTo(a.core->tcpPort()));   // the client connects to us meanwhile
    QTest::qWait(200);
    taken.first()->abort();   // and hangs up on the obfuscated connection
    QVERIFY2(waitUntil([&] { return askedFor(x.got, h.ed2k); }, 5000), qPrintable(log.join(QLatin1Char('\n'))));
    QTest::qWait(1000);
    QCOMPARE(taken.size(), 1);
    src->close();
    for (auto &t : taken) if (t) t->abort();
}

namespace {
// [kad-616] review r4: an eMule (MfcBuddy, AttachToAlreadyKnown on) that is only a source of files of ours; counts the
// connections it gets
struct PlainEmuleSource {
    QStringList log;   // before the instance: its stop still logs
    KadInstance a{false, false, 3600};
    MfcBuddy mfc{kMinute};
    int accepted = 0;
    int crypt = 0;   // [kad-616] r6 what the source entry says of the client's obfuscation (0x01: supported)
    QByteArray hash[5];
    std::unique_ptr<mx::RangeSource> src[5];
    bool up(QObject *ctx)
    {
        QObject::connect(&mfc.server, &QTcpServer::newConnection, ctx, [this] { ++accepted; });
        QObject::connect(a.core.get(), &Ed2kCore::logMessage, ctx, [this](const QString &l) { log << l; });
        return mfc.listen();
    }
    void open(int k)
    {
        mx::SearchSource s;
        s.net = mx::Net::Kad;
        s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=%3").arg(mfc.port()).arg(toHex(mfc.userHash)).arg(crypt);
        hash[k] = md4(QByteArray("kad-616 review r4 download ") + QByteArray::number(k));
        mx::FileHashes h;
        h.ed2k = hash[k];
        src[k].reset(a.kad->openSource(QStringLiteral("rev4-dl-%1").arg(k), h, 5000000, s));
        src[k]->open();
    }
    ~PlainEmuleSource()
    {
        for (auto &x : src) if (x) x->close();
        a.kad->stop();
        QTest::qWait(300);
    }
};
} // namespace

// [kad-616] review r4: two downloads of ours open their sources for the same client at once (a start, a search that adds
// sources to two downloads). connectedPeer() sees only connections through the hello, so the second source finds none
// and connects too: two connections to one eMule, which keeps the second (AttachToAlreadyKnown) and drops the first.
void TstKad::twoSourcesOpenedTogetherUseOneConnection()
{
    PlainEmuleSource t;
    QVERIFY(t.up(this));
    t.open(0);
    t.open(1);
    QVERIFY(waitUntil([&] { return askedFor(t.mfc.got, t.hash[0]) || askedFor(t.mfc.got, t.hash[1]); }, 5000));
    QTest::qWait(1500);
    qInfo("connections the client got: %d, replaced: %d", t.accepted, t.mfc.replaced);
    QVERIFY2(t.accepted == 1 && t.mfc.replaced == 0, qPrintable(t.log.join(QLatin1Char('\n'))));
}

// [kad-616] review r4: the hand-over in releaseConnection on its own. An ordinary connection (no Kad link, no upload):
// without the hand-over the first source's release closes it and the second, at its next tick, connects anew
void TstKad::handOverAloneOnAPlainConnection()
{
    PlainEmuleSource t;
    QVERIFY(t.up(this));
    t.open(0);
    QVERIFY(waitUntil([&] { return askedFor(t.mfc.got, t.hash[0]); }, 5000));
    t.open(1);
    QTest::qWait(2500);   // it waits (a tick has passed)
    QVERIFY(!askedFor(t.mfc.got, t.hash[1]));
    const QPointer<QTcpSocket> s0 = t.mfc.sock;
    t.src[0]->close();
    QVERIFY2(waitUntil([&] { return askedFor(t.mfc.got, t.hash[1]); }, 5000), qPrintable(t.log.join(QLatin1Char('\n'))));
    QVERIFY2(s0 && t.mfc.sock == s0 && t.accepted == 1, qPrintable(QStringLiteral("connections: %1\n%2").arg(t.accepted).arg(t.log.join(QLatin1Char('\n')))));
}

// [kad-616] review r4: letGo with a transfer running. The buddy downloads from us on the buddy link and Kad stops: the
// link is no longer Kad's, the upload on it goes on (an ordinary connection now)
void TstKad::buddyLinkUploadSurvivesKadStop()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    KadNode *node = plugin->node();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 21.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    MfcBuddy mfc(kMinute);
    QVERIFY(mfc.listen());
    mfc.offered();
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return node->hasBuddy() && mfc.open(); }, 10000));
    Writer q;
    q.hash16(sf.hashes.ed2k);
    mfc.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return mfc.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    PeerConnection *link = a.core->connectedPeer(mfc.userHash, lo, mfc.port());
    QVERIFY(link && link->keptOpen() && link->uploadRole);
    a.core->acquire(Ed2kCore::FacadeEd2k);   // the eD2k network runs on (in the program its plugin holds the core)
    auto unhold = qScopeGuard([&] { a.core->release(Ed2kCore::FacadeEd2k); });
    plugin->stop();
    QTest::qWait(1000);
    QVERIFY2(mfc.open(), qPrintable(QStringLiteral("Kad's stop closed the connection an upload runs on\n%1").arg(log.join(QLatin1Char('\n')))));
    link = a.core->connectedPeer(mfc.userHash, lo, mfc.port());
    QVERIFY(link && !link->keptOpen() && link->uploadRole);
    QCOMPARE(link->conn()->idleTimeoutMs(), qint64(120000));
    // the upload still serves: a block asked now is sent
    Writer r;
    r.hash16(sf.hashes.ed2k).u32(0).u32(0).u32(0).u32(10240).u32(0).u32(0);
    mfc.send(PROT_EDONKEY, OP_REQUESTPARTS, r.data());
    QVERIFY2(waitUntil([&] { return mfc.saw(PROT_EDONKEY, OP_SENDINGPART) || mfc.saw(PROT_EMULE, OP_COMPRESSEDPART); }, 5000),
             qPrintable(log.join(QLatin1Char('\n'))));
}

// [kad-616] review r4: two sources wait for the connection a third holds; the client closes it. Each waiter's tick finds
// no connection through the hello and connects: two connections to one eMule at once (the same as
// twoSourcesOpenedTogetherUseOneConnection: a connection still in its connect or hello is not seen)
void TstKad::waitersConnectOnceWhenTheConnectionCloses()
{
    PlainEmuleSource t;
    QVERIFY(t.up(this));
    t.open(0);
    QVERIFY(waitUntil([&] { return askedFor(t.mfc.got, t.hash[0]); }, 5000));
    t.open(1);
    t.open(2);
    QTest::qWait(2500);
    QVERIFY(!askedFor(t.mfc.got, t.hash[1]) && !askedFor(t.mfc.got, t.hash[2]));
    QCOMPARE(t.accepted, 1);
    t.mfc.drop();
    QVERIFY(waitUntil([&] { return askedFor(t.mfc.got, t.hash[1]) || askedFor(t.mfc.got, t.hash[2]); }, 8000));
    QTest::qWait(1500);
    qInfo("connections the client got: %d, replaced: %d", t.accepted, t.mfc.replaced);
    QVERIFY2(t.accepted == 2 && t.mfc.replaced == 0, qPrintable(t.log.join(QLatin1Char('\n'))));
}

// [kad-616] r5 (C), r6 (the reviewer's recommendation 1) five sources of one client start together; the client cannot
// be reached (it hangs up every connection before the hello, as an address that is stale now). eMule has one client
// object for all its files: one failed connect counts for all of them. Before r6 the first source failed and each of the
// others dialled in turn when the one before had failed, 2 s or more apart (about 4 minutes for 5 files from an address
// that times out): all end with the first now, within a second. With obfuscation offered, the plain retry after the
// failed obfuscated connect is made once for the client (2 connections), not once per file
void TstKad::pendingConnectFailsEndsTheWaiters_data()
{
    QTest::addColumn<int>("crypt");
    QTest::addColumn<int>("connections");
    QTest::newRow("plain") << 0 << 1;
    QTest::newRow("obfuscation offered: one plain retry") << 1 << 2;
}

void TstKad::pendingConnectFailsEndsTheWaiters()
{
    QFETCH(int, crypt);
    QFETCH(int, connections);
    PlainEmuleSource t;
    t.crypt = crypt;
    QVERIFY(t.up(this));
    connect(&t.mfc.server, &QTcpServer::newConnection, this, [&] { t.mfc.drop(); });   // every connection hung up at once
    QElapsedTimer since;
    since.start();
    for (int k = 0; k < 5; ++k) t.open(k);
    auto allFailed = [&] {
        for (const auto &x : t.src) if (x->state() != mx::RangeSource::Failed) return false;
        return true;
    };
    QVERIFY2(waitUntil(allFailed, 6000), qPrintable(QStringLiteral("%1 connections\n%2").arg(t.accepted).arg(t.log.join(QLatin1Char('\n')))));
    const qint64 took = since.elapsed();
    QTest::qWait(2500);   // more than a tick: nobody dials afterwards
    qInfo("5 sources of one unreachable client: all failed after %lld ms, %d connections", took, t.accepted);
    QVERIFY2(took < 1500, qPrintable(QString::number(took)));
    QCOMPARE(t.accepted, connections);
}

// [kad-616] r6 not when the source that dialled was closed by us (paused, removed) before the hello: its connection
// goes, and one of the sources that waited for it dials (one connection, not two); the other waits for that one
void TstKad::holderClosedByUsOneWaiterDials()
{
    PlainEmuleSource t;
    QVERIFY(t.up(this));
    t.mfc.deaf = true;
    t.open(0);
    t.open(1);
    t.open(2);
    QVERIFY(waitUntil([&] { return t.accepted == 1 && t.mfc.open(); }, 5000));
    QTest::qWait(300);
    // r6 (item 4) what the source list shows: the one that dialled connects, the others wait their turn
    QCOMPARE(t.src[0]->stateText(), QStringLiteral("Connecting..."));
    QCOMPARE(t.src[1]->stateText(), QStringLiteral("Asked for another file"));
    QCOMPARE(t.src[1]->state(), mx::RangeSource::Connecting);   // the state the engine counts and sorts by is the same
    t.src[0]->close();   // paused before the hello
    t.mfc.deaf = false;
    QVERIFY2(waitUntil([&] { return askedFor(t.mfc.got, t.hash[1]) || askedFor(t.mfc.got, t.hash[2]); }, 8000),
             qPrintable(t.log.join(QLatin1Char('\n'))));
    QTest::qWait(1500);
    qInfo("connections the client got: %d (the first closed by us), replaced: %d", t.accepted, t.mfc.replaced);
    QVERIFY2(t.accepted == 2 && t.mfc.replaced == 0, qPrintable(t.log.join(QLatin1Char('\n'))));
    QVERIFY(!(askedFor(t.mfc.got, t.hash[1]) && askedFor(t.mfc.got, t.hash[2])));   // one at a time on it
}

// [kad-616] r5 (L1) the buddy link stays after Kad stops (an upload on it) and closes later, in a new session, while a
// new buddy connect is being made: its closed handler reset m_buddyConnecting, and a second buddy connect could start
void TstKad::releasedBuddyLinkLeavesTheNextConnectAlone()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 31.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    MfcBuddy mfc(kMinute);
    QVERIFY(mfc.listen());
    mfc.offered();
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return plugin->node()->hasBuddy() && mfc.open(); }, 10000));
    Writer q;
    q.hash16(sf.hashes.ed2k);
    mfc.send(PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return mfc.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    a.core->acquire(Ed2kCore::FacadeEd2k);   // the eD2k network runs on (in the program its plugin holds the core)
    auto unhold = qScopeGuard([&] { a.core->release(Ed2kCore::FacadeEd2k); });
    plugin->stop();
    QVERIFY(mfc.open());   // the upload on it goes on
    plugin->start();
    QTcpServer silent;   // a new buddy offer whose connect stays in its hello
    QVERIFY(silent.listen(QHostAddress::LocalHost, 0));
    QVERIFY(plugin->kadRequestBuddy(lo, silent.serverPort(), 4672, md4(QByteArray("kad-616 r5 next buddy")), 0));
    mfc.drop();   // the old link closes now
    QTest::qWait(500);
    QTcpServer silent2;   // another offer (one to the same address is refused for that alone: Ed2kCore::connectPeerNow)
    QVERIFY(silent2.listen(QHostAddress::LocalHost, 0));
    QVERIFY2(!plugin->kadRequestBuddy(lo, silent2.serverPort(), 4672, md4(QByteArray("kad-616 r5 third buddy")), 0),
             qPrintable(QStringLiteral("a second buddy connect started while one is being made\n%1").arg(log.join(QLatin1Char('\n')))));
}

// [kad-616] r5 (L2) the upload queue is full when a client asks on the connection our download from it runs on: the
// refusal leaves that connection open
void TstKad::queueFullLeavesOurDownloadsConnection()
{
    UploadManager::setMaxQueueForTests(0);
    auto restore = qScopeGuard([] { UploadManager::setMaxQueueForTests(1000); });
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 32.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    EmuleFirewalled r(kMinute);
    QVERIFY(r.connectTo(a.core->tcpPort()));
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 r5 sample download 32"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:4662?uid=%1&crypt=0").arg(toHex(r.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("r5-dl-32"), h, 5000000, s));
    src->open();
    QVERIFY(waitUntil([&] { return askedFor(r.got, h.ed2k); }, 5000));
    Writer q;
    q.hash16(sf.hashes.ed2k);
    rawSend(&r.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QTest::qWait(1500);
    QVERIFY(!r.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ));
    QVERIFY2(r.open(), qPrintable(QStringLiteral("a full queue closed the connection our download runs on\n%1").arg(log.join(QLatin1Char('\n')))));
    src->close();
}

// [kad-616] r5 (C, L2) a source of the buddy starts while the buddy connect is being made: it takes that connection
// (no second one). Then we turn out reachable: the link is no longer the buddy, but our download on it goes on (letGo)
void TstKad::reachableKeepsTheLinkOurDownloadRunsOn()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600, false, true, false);   // no checks, not forced: open
    KadPlugin *plugin = a.kad.get();
    KadNode *node = plugin->node();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(kMinute);
    int accepted = 0;
    connect(&mfc.server, &QTcpServer::newConnection, this, [&] { ++accepted; });
    QVERIFY(mfc.listen());
    mfc.offered();
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 r5 sample download 33"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("r5-dl-33"), h, 5000000, s));
    src->open();
    QVERIFY2(waitUntil([&] { return askedFor(mfc.got, h.ed2k) && node->counters().buddiesFound == 1 && !node->hasBuddy(); }, 5000),
             qPrintable(log.join(QLatin1Char('\n'))));
    QTest::qWait(1000);
    PeerConnection *pc = a.core->connectedPeer(mfc.userHash, lo, mfc.port());
    QVERIFY2(mfc.open() && accepted == 1 && pc && !pc->keptOpen() && pc->downloadSink(), qPrintable(log.join(QLatin1Char('\n'))));
    src->close();
}

// [kad-616] r5 (C, L2) a TCP firewall check of ours to a node is being made when a source of that node starts: the source
// takes that connection, and the check's close 5 s later leaves it to our download (letGo)
void TstKad::firewallCheckConnectionLeftToOurSource()
{
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(kMinute);
    int accepted = 0;
    connect(&mfc.server, &QTcpServer::newConnection, this, [&] { ++accepted; });
    QVERIFY(mfc.listen());
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadTcpFirewallCheck(lo, mfc.port(), mfc.userHash, 0));
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 r5 sample download 34"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("r5-dl-34"), h, 5000000, s));
    src->open();
    QVERIFY(waitUntil([&] { return askedFor(mfc.got, h.ed2k) && mfc.saw(PROT_EMULE, OP_KAD_FWTCPCHECK_ACK); }, 5000));
    QTest::qWait(6500);   // past the check's 5 s
    QVERIFY2(mfc.open() && accepted == 1, qPrintable(QStringLiteral("connections %1\n%2").arg(accepted).arg(log.join(QLatin1Char('\n')))));
    src->close();
}

// [kad-616] r5 (C, L2) a slot comes free for a queued HighID client that is not connected while a source of ours is
// dialling it: the slot waits for that connection (UploadManager::process), no call of its own
void TstKad::slotWaitsForOurConnectionBeingMade()
{
    UploadManager::setNoRequestTimesForTests(1500, 3000);
    auto restore = qScopeGuard([] { UploadManager::setNoRequestTimesForTests(45000, 90000); });
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    a.settings.setValue(QStringLiteral("ed2k/uploadSlots"), 1);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 35.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    Writer q;
    q.hash16(sf.hashes.ed2k);
    EmuleFirewalled holder(kMinute);   // has the one slot, asks for nothing: given back after 1.5 s
    holder.userHash = md4(QByteArray("kad-616 r5 slot holder"));
    QVERIFY(holder.connectTo(a.core->tcpPort()));
    rawSend(&holder.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return holder.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    MfcBuddy mfc(kMinute);   // the HighID client's listening side
    int accepted = 0;
    connect(&mfc.server, &QTcpServer::newConnection, this, [&] { ++accepted; });
    QVERIFY(mfc.listen());
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    {   // it asks for a slot on a connection of its own (HighID: its address is its ID), is queued, and that one closes
        QTcpSocket x;
        QByteArray buf;
        QList<RawPkt> got;
        connect(&x, &QTcpSocket::readyRead, this, [&] { got << rawTake(buf += x.readAll()); });
        x.connectToHost(QHostAddress::LocalHost, a.core->tcpPort());
        QVERIFY(x.waitForConnected(5000));
        rawSend(&x, PROT_EDONKEY, OP_HELLO, rawHello(true, mfc.userHash, mfc.port(), mfc.kadUdpPort, lo));
        QVERIFY(waitUntil([&] { for (const RawPkt &p : got) if (p.opcode == OP_HELLOANSWER) return true; return false; }, 5000));
        rawSend(&x, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
        QVERIFY(waitUntil([&] { for (const RawPkt &p : got) if (p.opcode == OP_QUEUERANK || p.opcode == OP_QUEUERANKING) return true; return false; }, 5000));
        x.disconnect(this);
        x.abort();
    }
    QVERIFY(waitUntil([&] { return !a.core->connectedPeer(mfc.userHash, lo, mfc.port()); }, 5000));   // the core saw it go
    // a source of ours dials it; its hello answer is held back for now
    mfc.deaf = true;
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 r5 sample download 35"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("r5-dl-35"), h, 5000000, s));
    src->open();
    QVERIFY(waitUntil([&] { return accepted == 1 && mfc.open(); }, 5000));
    QVERIFY(waitUntil([&] { return holder.saw(PROT_EDONKEY, OP_OUTOFPARTREQS); }, 6000));   // the slot is free
    QTest::qWait(1000);
    QCOMPARE(accepted, 1);   // no call of its own for the slot
    mfc.deaf = false;
    mfc.send(PROT_EDONKEY, OP_HELLOANSWER, rawHello(false, mfc.userHash, mfc.port(), mfc.kadUdpPort, lo));
    QVERIFY2(waitUntil([&] { return mfc.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000), qPrintable(log.join(QLatin1Char('\n'))));
    QCOMPARE(accepted, 1);
    src->close();
}

namespace {
QList<mx::SharedFile> paceLibrary(int count)
{
    static const char *const words[] = {"sample", "show", "river", "stone", "harbor", "lantern", "meadow", "orbit", "canyon", "willow",
                                        "copper", "violet", "summit", "falcon", "garden", "marble", "thunder", "island", "cedar", "comet"};
    QList<mx::SharedFile> files;
    for (int i = 0; i < count; ++i)
        files << sampleFile(QStringLiteral("%1 %2 %3 episode%4.mkv").arg(QLatin1String(words[i % 20]), QLatin1String(words[(i / 20) % 20]),
                                                                          QLatin1String(words[(i / 400) % 20])).arg(i), i);
    return files;
}
} // namespace

// [kad-616] r5 the faster source pace on a network where every per-node limit applies on both sides (addresses of
// 198.18.0.0/15, kept for benchmark tests and given to nobody; the LAN simulations skip the limits): 120 nodes, 18 of
// them gone, a publisher that ran for half an hour (its routing table full). With only about a hundred contacts the
// per-node limit, not the pace, is what holds the stores back, so the faster pace stays on for the whole run: the worst
// case for what a node receives. Firewalled: the buddy search runs for 10 minutes (FINDBUDDY_REQ), then a buddy comes
// (every entry due). What any single node received from us in any minute, per kind, against what eMule and aMule take
// from one address (PacketTracking: KADEMLIA2_REQ 10, PUBLISH_SOURCE_REQ 2, PUBLISH_KEY_REQ 3, FINDBUDDY_REQ 2)
void TstKad::publishPaceInsideNodeLimits_data()
{
    QTest::addColumn<int>("files");
    QTest::addColumn<bool>("firewalled");
    QTest::addColumn<bool>("warm");
    QTest::newRow("1200 files, open") << 1200 << false << true;
    QTest::newRow("1200 files, firewalled with a buddy") << 1200 << true << true;
    QTest::newRow("5000 files, open") << 5000 << false << true;
    QTest::newRow("5000 files, firewalled with a buddy") << 5000 << true << true;
    // right after the start (about 20 contacts) and for two hours: the lookups' later steps reached 11 and 12
    // KADEMLIA2_REQ a minute to one node before lookupSendRequest checked them too
    QTest::newRow("1200 files, open, just started, 2 hours") << 1200 << false << false;
}

void TstKad::publishPaceInsideNodeLimits()
{
    QFETCH(int, files);
    QFETCH(bool, firewalled);
    QFETCH(bool, warm);
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 120; ++i)
        addSimNode(net, nodes, QStringLiteral("198.18.%1.1").arg(i), KadId::fromHash(md4("pace " + QByteArray::number(i))), helperConfig(true));
    KadConfig cfg = firewalled ? firewalledConfig(true) : helperConfig(true);
    cfg.maxPacketsPerSec = KadConfig().maxPacketsPerSec;
    cfg.buddies = firewalled;
    cfg.findBuddyDelaySecs = 60;
    cfg.fastPublishPace = qEnvironmentVariableIntValue("MX_TEST_SLOW_PACE") == 0;   // the old pace, for the report's comparison
    SimNode *host = addSimNode(net, nodes, QStringLiteral("198.19.0.10"), KadId::fromHash(md4(QByteArray("pace publisher"))), cfg);
    KadNode *pub = host->node.get();
    QVERIFY(bootSim(net, nodes));
    for (int i = 100; i < 118; ++i) net.offline.insert(nodes[size_t(i)]->ip);
    if (warm) net.run(30 * 60);   // the routing tables fill: a start of the library, not of Kad
    const int contacts = pub->contacts();
    net.recordSent = true;
    pub->setSharedFiles(paceLibrary(files));
    int minutes = 0;
    if (firewalled) {
        net.run(10 * 60);
        minutes += 10;
        QVERIFY(pub->counters().buddySearches > 0);   // api
        QCOMPARE(pub->publishedFileCount(), 0);
        pub->buddyConnected(nodes[0]->ip, nodes[0]->port);
    }
    net.run((warm ? 30 : 120) * 60);
    minutes += warm ? 30 : 120;
    quint64 flood = 0;
    for (auto &n : nodes) if (n.get() != host) flood += n->node->counters().droppedFlood;
    const int req = worstPerMinute(net, host->ip, KADEMLIA2_REQ), src = worstPerMinute(net, host->ip, KADEMLIA2_PUBLISH_SOURCE_REQ),
              key = worstPerMinute(net, host->ip, KADEMLIA2_PUBLISH_KEY_REQ), buddy = worstPerMinute(net, host->ip, KADEMLIA_FINDBUDDY_REQ);
    qInfo("%s pace, %d contacts, %d virtual min: per node and minute at most %d KADEMLIA2_REQ, %d PUBLISH_SOURCE_REQ, %d PUBLISH_KEY_REQ, "
          "%d FINDBUDDY_REQ; %llu dropped as flood; %d files stored, %llu turns and %llu requests held; faster pace began %llu times, on: %d",
          cfg.fastPublishPace ? "faster" : "old", contacts, minutes, req, src, key, buddy, flood, pub->publishedFileCount(),
          pub->counters().storeStartsHeld, pub->counters().storeRequestsHeld, pub->counters().fastPaceRuns, int(pub->fastPublishPace()));   // api
    if (cfg.fastPublishPace) QVERIFY(pub->fastPublishPace());   // held back by the limits: still most of the files due
    QVERIFY2(req <= 10, qPrintable(QString::number(req)));
    QVERIFY2(src <= 2, qPrintable(QString::number(src)));
    QVERIFY2(key <= 3, qPrintable(QString::number(key)));
    QVERIFY2(buddy <= 2, qPrintable(QString::number(buddy)));
    QVERIFY(!firewalled || buddy > 0);
    QCOMPARE(flood, quint64(0));
    QVERIFY(pub->publishedFileCount() > 0);
}

// [kad-616] r5 the faster pace begins when most files are due and ends with the round: an open node with 1,200 files
// (the LAN simulation of buddyComesAndGoesLargeLibrary, where the pace is the limit) stores all of them in about 22 minutes
// (one start a second until fewer than 50 are due; at one each 2 s it took 41), drops back to one each 2 s, and does
// not begin again while the entries live (an hour and a half: no flapping). The report's other numbers come from the
// same row with MX_TEST_SLOW_PACE=1 (the old pace), MX_TEST_PACE_FILES and MX_TEST_PACE_FIREWALLED=1 (a buddy at once);
// only the default is checked
void TstKad::publishPaceFastRoundStartsAndEnds()
{
    const int count = qEnvironmentVariableIsSet("MX_TEST_PACE_FILES") ? qEnvironmentVariableIntValue("MX_TEST_PACE_FILES") : 1200;
    const bool firewalled = qEnvironmentVariableIntValue("MX_TEST_PACE_FIREWALLED") != 0;
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 120; ++i)
        addSimNode(net, nodes, QStringLiteral("10.44.%1.1").arg(i), KadId::fromHash(md4("round " + QByteArray::number(i))), helperConfig(true, true));
    KadConfig cfg = firewalled ? firewalledConfig(true, true) : helperConfig(true, true);
    cfg.maxPacketsPerSec = KadConfig().maxPacketsPerSec;
    cfg.buddies = false;   // the buddy comes from the test
    cfg.fastPublishPace = qEnvironmentVariableIntValue("MX_TEST_SLOW_PACE") == 0;
    SimNode *host = addSimNode(net, nodes, QStringLiteral("10.30.11.1"), KadId::fromHash(md4(QByteArray("round publisher"))), cfg);
    KadNode *pub = host->node.get();
    QVERIFY(bootSim(net, nodes));
    for (int i = 100; i < 118; ++i) net.offline.insert(nodes[size_t(i)]->ip);
    pub->setSharedFiles(paceLibrary(count));
    if (firewalled) pub->buddyConnected(nodes[0]->ip, nodes[0]->port);
    int allAt = -1, fastOffAt = -1;
    QStringList row;
    for (int m = 1; m <= (count > 1200 ? 200 : 90); ++m) {
        net.run(60);
        if (allAt < 0 && pub->publishedFileCount() == count) allAt = m;
        if (fastOffAt < 0 && m > 1 && !pub->fastPublishPace()) fastOffAt = m;
        if (m % 5 == 0) row << QStringLiteral("%1:%2%3").arg(m).arg(pub->publishedFileCount()).arg(pub->fastPublishPace() ? QStringLiteral("F") : QString());
    }
    qInfo("%s, %s pace: all %d after %d min, faster pace off at minute %d, began %llu times (minute:stored, F = faster): %s",
          firewalled ? "firewalled with a buddy" : "open", cfg.fastPublishPace ? "faster" : "old", count, allAt, fastOffAt,
          pub->counters().fastPaceRuns, qPrintable(row.join(QLatin1Char(' '))));
    if (!cfg.fastPublishPace || count != 1200 || firewalled) return;
    QVERIFY(allAt > 0 && allAt <= 25);
    QVERIFY(fastOffAt > 0 && fastOffAt <= allAt);   // fewer than 50 due before the last ones are stored
    QCOMPARE(pub->counters().fastPaceRuns, quint64(1));
    QVERIFY(!pub->fastPublishPace());
}

// [kad-616] review r5: a source of the node takes our buddy connect while it is in its hello (connectNow: a connection
// being made with no sink is adopted). The download is removed before the hello ends (the user pauses it, the engine
// drops the source, the file completes from other sources): releaseConnection closes what is not through its hello,
// and the buddy connect goes with it (the same for a Kad firewall check, and for the call to a queued client whose slot
// came: UploadManager::peerClosed then forgets the client). The source did not open that connection: it must leave it
// as it found it
void TstKad::adoptedBuddyConnectOutlivesItsSource()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(kMinute);
    int accepted = 0;
    connect(&mfc.server, &QTcpServer::newConnection, this, [&] { ++accepted; });
    QVERIFY(mfc.listen());
    mfc.offered();
    mfc.deaf = true;   // its hello answer is held back for now
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return accepted == 1 && mfc.open(); }, 5000));
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 review r5 sample download 41"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("rev5-dl-41"), h, 5000000, s));
    src->open();
    QTest::qWait(500);
    QCOMPARE(accepted, 1);   // it took the buddy connect (C)
    src->close();   // removed before the hello ends
    src.reset();
    QTest::qWait(300);
    mfc.deaf = false;
    mfc.send(PROT_EDONKEY, OP_HELLOANSWER, rawHello(false, mfc.userHash, mfc.port(), mfc.kadUdpPort, lo));
    QVERIFY2(waitUntil([&] { return plugin->node()->hasBuddy() && mfc.open(); }, 3000),
             qPrintable(QStringLiteral("the buddy connect went with the source\n%1").arg(log.join(QLatin1Char('\n')))));
    QCOMPARE(accepted, 1);
}

// [kad-616] r6 the reviewer's condition 1, the upload side: a slot comes free for a queued HighID client that is not
// connected, our call to it is in its hello when a source of ours for that client starts and takes the call (connectNow),
// and the source is removed before the hello ends. The call goes on, and the client gets its slot on it: before, the
// source closed the call and the upload side forgot the client (UploadManager::peerClosed: a call that never got through)
void TstKad::adoptedUploadCallOutlivesItsSource()
{
    UploadManager::setNoRequestTimesForTests(1500, 3000);
    auto restore = qScopeGuard([] { UploadManager::setNoRequestTimesForTests(45000, 90000); });
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    a.settings.setValue(QStringLiteral("ed2k/uploadSlots"), 1);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    const QString path = makeRandomFile(QDir(a.dir.path()).filePath(QStringLiteral("Sample Show 51.mkv")), 300000);
    const mx::SharedFile sf = a.lib.addFile(path);
    plugin->setSharedFiles(a.lib.sharedFiles());
    Writer q;
    q.hash16(sf.hashes.ed2k);
    EmuleFirewalled holder(kMinute);   // has the one slot, asks for nothing: given back after 1.5 s
    holder.userHash = md4(QByteArray("kad-616 r6 slot holder"));
    QVERIFY(holder.connectTo(a.core->tcpPort()));
    rawSend(&holder.sock, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
    QVERIFY(waitUntil([&] { return holder.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000));
    MfcBuddy mfc(kMinute);   // the HighID client's listening side
    int accepted = 0;
    connect(&mfc.server, &QTcpServer::newConnection, this, [&] { ++accepted; });
    QVERIFY(mfc.listen());
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    {   // it asks for a slot on a connection of its own, is queued, and that one closes
        QTcpSocket x;
        QByteArray buf;
        QList<RawPkt> got;
        connect(&x, &QTcpSocket::readyRead, this, [&] { got << rawTake(buf += x.readAll()); });
        x.connectToHost(QHostAddress::LocalHost, a.core->tcpPort());
        QVERIFY(x.waitForConnected(5000));
        rawSend(&x, PROT_EDONKEY, OP_HELLO, rawHello(true, mfc.userHash, mfc.port(), mfc.kadUdpPort, lo));
        QVERIFY(waitUntil([&] { for (const RawPkt &p : got) if (p.opcode == OP_HELLOANSWER) return true; return false; }, 5000));
        rawSend(&x, PROT_EDONKEY, OP_STARTUPLOADREQ, q.data());
        QVERIFY(waitUntil([&] { for (const RawPkt &p : got) if (p.opcode == OP_QUEUERANK || p.opcode == OP_QUEUERANKING) return true; return false; }, 5000));
        x.disconnect(this);
        x.abort();
    }
    QVERIFY(waitUntil([&] { return !a.core->connectedPeer(mfc.userHash, lo, mfc.port()); }, 5000));
    mfc.deaf = true;   // our call's hello answer is held back for now
    QVERIFY(waitUntil([&] { return holder.saw(PROT_EDONKEY, OP_OUTOFPARTREQS); }, 6000));   // the slot is free: we call
    QVERIFY(waitUntil([&] { return accepted == 1 && mfc.open(); }, 5000));
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 r6 sample download 51"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("r6-dl-51"), h, 5000000, s));
    src->open();
    QTest::qWait(300);
    QCOMPARE(accepted, 1);   // it took our call
    src->close();            // removed before the hello ends
    src.reset();
    QTest::qWait(300);
    mfc.deaf = false;
    mfc.send(PROT_EDONKEY, OP_HELLOANSWER, rawHello(false, mfc.userHash, mfc.port(), mfc.kadUdpPort, lo));
    QVERIFY2(waitUntil([&] { return mfc.saw(PROT_EDONKEY, OP_ACCEPTUPLOADREQ); }, 5000),
             qPrintable(QStringLiteral("the queued client lost its slot with the source\n%1").arg(log.join(QLatin1Char('\n')))));
    QCOMPARE(accepted, 1);
}

// [kad-616] r6 the reviewer's condition 1, a Kad TCP firewall check: a source of the node takes our check connection in
// its hello and is removed before the hello ends; the check still answers (OP_KAD_FWTCPCHECK_ACK) on it
void TstKad::adoptedFirewallCheckOutlivesItsSource()
{
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(false, false, 3600);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(kMinute);
    int accepted = 0;
    connect(&mfc.server, &QTcpServer::newConnection, this, [&] { ++accepted; });
    QVERIFY(mfc.listen());
    mfc.deaf = true;
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadTcpFirewallCheck(lo, mfc.port(), mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return accepted == 1 && mfc.open(); }, 5000));
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 r6 sample download 52"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("r6-dl-52"), h, 5000000, s));
    src->open();
    QTest::qWait(300);
    QCOMPARE(accepted, 1);
    src->close();
    src.reset();
    QTest::qWait(300);
    mfc.deaf = false;
    mfc.send(PROT_EDONKEY, OP_HELLOANSWER, rawHello(false, mfc.userHash, mfc.port(), mfc.kadUdpPort, lo));
    QVERIFY2(waitUntil([&] { return mfc.saw(PROT_EMULE, OP_KAD_FWTCPCHECK_ACK); }, 5000),
             qPrintable(QStringLiteral("the firewall check went with the source\n%1").arg(log.join(QLatin1Char('\n')))));
    QCOMPARE(accepted, 1);
}

// [kad-616] review r5 (6.15 already): Kad stops while a buddy connect is in its hello (the eD2k network runs on). The
// connect is not m_buddyPc yet, so stop() leaves it alone and its handshake handler still runs: m_node is still there,
// so the stopped plugin takes it as its buddy (kept open 30 minutes, the stopped node told buddyConnected) and the eD2k
// side may name that buddy (LocalCaps buddyIp) while Kad is off
void TstKad::kadStopDuringBuddyHelloTakesNoBuddy()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(kMinute);
    int accepted = 0;
    connect(&mfc.server, &QTcpServer::newConnection, this, [&] { ++accepted; });
    QVERIFY(mfc.listen());
    mfc.offered();
    mfc.deaf = true;
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return accepted == 1 && mfc.open(); }, 5000));
    a.core->acquire(Ed2kCore::FacadeEd2k);   // the eD2k network runs on (in the program its plugin holds the core)
    auto unhold = qScopeGuard([&] { a.core->release(Ed2kCore::FacadeEd2k); });
    plugin->stop();
    mfc.deaf = false;
    mfc.send(PROT_EDONKEY, OP_HELLOANSWER, rawHello(false, mfc.userHash, mfc.port(), mfc.kadUdpPort, lo));
    QTest::qWait(1500);
    const PeerConnection *pc = a.core->connectedPeer(mfc.userHash, lo, mfc.port());
    qInfo("after the hello: node has a buddy %d, caps buddy ip %u, connection open %d kept %d", int(plugin->node()->hasBuddy()),
          a.core->caps().buddyIp, int(pc != nullptr), int(pc && pc->keptOpen()));
    QVERIFY2(!plugin->node()->hasBuddy() && a.core->caps().buddyIp == 0 && !(pc && pc->keptOpen()),
             qPrintable(log.join(QLatin1Char('\n'))));
}

// [kad-616] r6 the reviewer's condition 2, a stop followed at once by a start: the old run's buddy connect ends its
// hello in the new run. It is not taken as the new run's buddy (the new run asked for another one), it does not end the
// new run's own buddy connect when it closes, and the eD2k side names no buddy
void TstKad::kadRestartDuringBuddyHelloTakesNoOldBuddy()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    connect(plugin, &mx::NetworkPlugin::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(kMinute);
    int accepted = 0;
    connect(&mfc.server, &QTcpServer::newConnection, this, [&] { ++accepted; });
    QVERIFY(mfc.listen());
    mfc.offered();
    mfc.deaf = true;
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return accepted == 1 && mfc.open(); }, 5000));
    a.core->acquire(Ed2kCore::FacadeEd2k);   // the eD2k network runs on
    auto unhold = qScopeGuard([&] { a.core->release(Ed2kCore::FacadeEd2k); });
    plugin->stop();
    plugin->start();
    QTcpServer silent;   // the new run's buddy offer, its connect stays in its hello
    QVERIFY(silent.listen(QHostAddress::LocalHost, 0));
    QVERIFY(plugin->kadRequestBuddy(lo, silent.serverPort(), 4672, md4(QByteArray("kad-616 r6 new run buddy")), 0));
    mfc.deaf = false;
    mfc.send(PROT_EDONKEY, OP_HELLOANSWER, rawHello(false, mfc.userHash, mfc.port(), mfc.kadUdpPort, lo));
    QTest::qWait(1500);
    QTcpServer silent2;
    QVERIFY(silent2.listen(QHostAddress::LocalHost, 0));
    const bool another = plugin->kadRequestBuddy(lo, silent2.serverPort(), 4672, md4(QByteArray("kad-616 r6 third buddy")), 0);
    qInfo("after the old hello: node has a buddy %d, caps buddy ip %u, old link open %d, another connect taken %d",
          int(plugin->node()->hasBuddy()), a.core->caps().buddyIp, int(mfc.open()), int(another));
    QVERIFY2(!plugin->node()->hasBuddy() && a.core->caps().buddyIp == 0 && !mfc.open() && !another, qPrintable(log.join(QLatin1Char('\n'))));
}

// [kad-616] r6 the Connection Test's Kad "Published" row counts the library's copies (paths), as the eD2k row, the status
// line and the local API do: a file under two paths is one Kad entry but two shared files (it said 2 where the others say 3)
void TstKad::kadPublishedRowCountsCopies()
{
    KadInstance a(false, false, 3600);
    mx::SharedFile one = sampleFile(QStringLiteral("Sample Show 61.mkv"), 61), copy = one, other = sampleFile(QStringLiteral("Sample Show 62.mkv"), 62);
    one.path = QStringLiteral("/library/a/Sample Show 61.mkv");
    copy.path = QStringLiteral("/library/b/Sample Show 61.mkv");
    other.path = QStringLiteral("/library/a/Sample Show 62.mkv");
    a.kad->setSharedFiles({one, copy, other});
    QCOMPARE(a.kad->node()->sharedFileCount(), 2);   // Kad publishes each hash once
    mx::DiagItem pub;
    for (const mx::DiagItem &it : a.kad->diagnostics().items) if (it.id == QLatin1String("kad.publish")) pub = it;
    const QString result = pub.result;
    QVERIFY2(result.startsWith(QLatin1String("0 of 3 files")), qPrintable(result));
}

namespace {
// [kad-616] review r5: what an eMule or aMule node makes of what one sender sends it, request kind by request kind: a
// bucket that holds one minute, refilled with time, each request costs 60 s / the kind's limit; a request that takes it
// below 0 is dropped, below -3 minutes the sender is banned. The limits are the stricter of eMule's and OctoMX's own
// (inFloodAllowed): PUBLISH_KEY 3, PUBLISH_SOURCE 2
struct BucketVerdict {
    int requests = 0, dropped = 0, banned = 0;
    qint64 lowest = 60000;
    quint8 lowestOp = 0;
    QMap<quint8, int> droppedByOp;
};
BucketVerdict emuleBuckets(const SimNet &net, quint32 from)
{
    const auto perMinute = [](quint8 op) -> int {
        switch (op) {
        case KADEMLIA2_BOOTSTRAP_REQ: return 2;
        case KADEMLIA2_HELLO_REQ: return 3;
        case KADEMLIA2_REQ: return 10;
        case KADEMLIA2_SEARCH_NOTES_REQ: case KADEMLIA2_SEARCH_KEY_REQ: case KADEMLIA2_SEARCH_SOURCE_REQ: return 3;
        case KADEMLIA2_PUBLISH_KEY_REQ: return 3;
        case KADEMLIA2_PUBLISH_SOURCE_REQ: case KADEMLIA2_PUBLISH_NOTES_REQ: return 2;
        case KADEMLIA_FIREWALLED_REQ: case KADEMLIA_FIREWALLED2_REQ: case KADEMLIA_FINDBUDDY_REQ: return 2;
        case KADEMLIA_CALLBACK_REQ: return 1;
        case KADEMLIA2_PING: return 2;
        default: return 0;
        }
    };
    struct Bucket { qint64 tokens = 60000, at = 0; };
    QHash<quint64, Bucket> buckets;
    BucketVerdict v;
    for (const SimNet::Sent &s : net.sent) {
        if (s.from != from) continue;
        const int n = perMinute(s.op);
        if (!n) continue;
        ++v.requests;
        const quint8 op = s.op == KADEMLIA_FIREWALLED2_REQ ? quint8(KADEMLIA_FIREWALLED_REQ) : s.op;
        const quint64 key = (quint64(s.to) << 8) | op;
        auto it = buckets.find(key);
        if (it == buckets.end()) it = buckets.insert(key, Bucket{60000, s.ms});
        it->tokens = qMin<qint64>(60000, it->tokens + (s.ms - it->at)) - 60000 / n;
        it->at = s.ms;
        if (it->tokens < v.lowest) { v.lowest = it->tokens; v.lowestOp = op; }
        if (it->tokens < -180000) ++v.banned;
        else if (it->tokens < 0) { ++v.dropped; ++v.droppedByOp[op]; }
    }
    return v;
}
} // namespace

// [kad-616] review r5: the faster pace against a real eMule receiver (a token bucket, not our 61 s window), with the
// user's keyword searches running alongside (one every 2 minutes) and the datagram budget (80 a second) watched: no
// request of ours is dropped by any node, nobody bans us, no datagram is dropped by our own budget
void TstKad::publishPaceAtAnEmuleNode_data()
{
    QTest::addColumn<int>("files");
    QTest::addColumn<bool>("firewalled");
    QTest::addColumn<bool>("warm");
    QTest::newRow("1200 files, open, just started, 2 hours") << 1200 << false << false;
    QTest::newRow("5000 files, firewalled with a buddy") << 5000 << true << true;
}

void TstKad::publishPaceAtAnEmuleNode()
{
    QFETCH(int, files);
    QFETCH(bool, firewalled);
    QFETCH(bool, warm);
    SimNet net;
    std::vector<std::unique_ptr<SimNode>> nodes;
    for (int i = 0; i < 120; ++i)
        addSimNode(net, nodes, QStringLiteral("198.18.%1.1").arg(i), KadId::fromHash(md4("pace " + QByteArray::number(i))), helperConfig(true));
    KadConfig cfg = firewalled ? firewalledConfig(true) : helperConfig(true);
    cfg.maxPacketsPerSec = KadConfig().maxPacketsPerSec;
    cfg.buddies = firewalled;
    cfg.findBuddyDelaySecs = 60;
    cfg.fastPublishPace = qEnvironmentVariableIntValue("MX_TEST_SLOW_PACE") == 0;
    SimNode *host = addSimNode(net, nodes, QStringLiteral("198.19.0.10"), KadId::fromHash(md4(QByteArray("pace publisher"))), cfg);
    KadNode *pub = host->node.get();
    QVERIFY(bootSim(net, nodes));
    for (int i = 100; i < 118; ++i) net.offline.insert(nodes[size_t(i)]->ip);
    if (warm) net.run(30 * 60);
    const quint64 rateDrops0 = pub->counters().droppedRate;
    net.recordSent = true;
    pub->setSharedFiles(paceLibrary(files));
    if (firewalled) {
        net.run(10 * 60);
        pub->buddyConnected(nodes[0]->ip, nodes[0]->port);
    }
    int searches = 0, searchesDone = 0;
    connect(pub, &KadNode::searchDone, this, [&](quint32) { ++searchesDone; });
    static const char *const words[] = {"river stone", "harbor lantern", "meadow orbit", "canyon willow", "copper violet"};
    const int minutes = warm ? 30 : 120;
    for (int m = 0; m < minutes; ++m) {
        if (m % 2 == 0) {
            mx::SearchQuery q;
            q.id = quint32(900 + m);
            q.text = QLatin1String(words[(m / 2) % 5]);
            if (pub->search(q)) ++searches;
        }
        net.run(60);
    }
    net.run(60);
    const BucketVerdict v = emuleBuckets(net, host->ip);
    QStringList byOp;
    for (auto it = v.droppedByOp.cbegin(); it != v.droppedByOp.cend(); ++it) byOp << QStringLiteral("0x%1:%2").arg(it.key(), 2, 16, QLatin1Char('0')).arg(it.value());
    const quint64 rateDrops = pub->counters().droppedRate - rateDrops0;
    const KadCounters &c = pub->counters();
    qInfo("%s pace: %d requests, at an eMule node %d dropped (%s), %d over the ban line, lowest bucket %lld ms (op 0x%02x); "
          "%llu datagrams dropped by our budget; %d of %d searches done; %d files stored, %.1f nodes per store (%llu stores, %llu unanswered), %llu requests held",
          cfg.fastPublishPace ? "faster" : "old", v.requests, v.dropped, qPrintable(byOp.join(QLatin1Char(' '))), v.banned, v.lowest, v.lowestOp,
          rateDrops, searchesDone, searches, pub->publishedFileCount(), c.storesDone ? double(c.storeNodes) / double(c.storesDone) : 0.0,
          c.storesDone, c.storesUnanswered, c.storeRequestsHeld);
    QCOMPARE(v.banned, 0);
    QVERIFY2(v.dropped == 0, qPrintable(byOp.join(QLatin1Char(' '))));
    QCOMPARE(rateDrops, quint64(0));
    QVERIFY(searches > 0 && searchesDone == searches);
}

// [kad-616] review r6: a connection taken over in its hello whose starter and taker are both gone (the source removed,
// then Kad stopped; the eD2k network runs on) and whose peer never answers the hello: nothing of ours holds it, it ends
// by the 40 s hello timeout (PeerConnection), not later
void TstKad::orphanedBuddyConnectEndsByItsHelloTimeout()
{
    BuddyTimes times;
    QStringList log;   // before the instance: its stop still logs
    KadInstance a(true, true, 3600, false, true, false);
    KadPlugin *plugin = a.kad.get();
    connect(a.core.get(), &Ed2kCore::logMessage, this, [&](const QString &l) { log << l; });
    MfcBuddy mfc(60 * kMinute);   // its own 15-minute timeout far away
    int accepted = 0;
    connect(&mfc.server, &QTcpServer::newConnection, this, [&] { ++accepted; });
    QVERIFY(mfc.listen());
    mfc.offered();
    mfc.deaf = true;   // never answers the hello
    const quint32 lo = ipFromString(QStringLiteral("127.0.0.1"));
    QVERIFY(plugin->kadRequestBuddy(lo, mfc.port(), mfc.kadUdpPort, mfc.userHash, 0));
    QVERIFY(waitUntil([&] { return accepted == 1 && mfc.open(); }, 5000));
    QElapsedTimer since;
    since.start();
    mx::FileHashes h;
    h.ed2k = md4(QByteArray("kad-616 review r6 sample download 51"));
    mx::SearchSource s;
    s.net = mx::Net::Kad;
    s.uri = QStringLiteral("ed2k-peer://127.0.0.1:%1?uid=%2&crypt=0").arg(mfc.port()).arg(toHex(mfc.userHash));
    std::unique_ptr<mx::RangeSource> src(plugin->openSource(QStringLiteral("rev6-dl-51"), h, 5000000, s));
    src->open();
    QTest::qWait(300);
    QCOMPARE(accepted, 1);   // taken over
    src->close();
    src.reset();
    a.core->acquire(Ed2kCore::FacadeEd2k);
    auto unhold = qScopeGuard([&] { a.core->release(Ed2kCore::FacadeEd2k); });
    plugin->stop();
    QVERIFY(mfc.open());   // left as it was found
    QVERIFY2(waitUntil([&] { return !mfc.open(); }, 47000), qPrintable(log.join(QLatin1Char('\n'))));
    qInfo("the orphaned connect ended after %lld ms", since.elapsed());
    QVERIFY(since.elapsed() >= 35000);
    QCOMPARE(accepted, 1);
}

QTEST_GUILESS_MAIN(TstKad)
#include "tst_kad.moc"

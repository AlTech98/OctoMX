// SPDX-License-Identifier: GPL-3.0-or-later
// The test vectors of the ed3k specification (tests/vectors-v1.md at the commit of ed3k_version.h; file
// names and the signed record are our own, made the same way) and hostile input for every parser. At d674522 only
// the hop vectors changed (hops.md 2.3, cells instead of key streams and control records), which OctoMX does not
// build; every vector checked here is the same as at 334c62b.
#include <QtTest/QtTest>

#include "ed3k_base.h"
#include "ed3k_node.h"
#include "ed3k_tree.h"
#include "ed3k_wire.h"
#include "ed3k_words.h"
#include "ed3k_kinds.h"
#include "ed3k_zstd.h"
#include "mxhash/blake3.h"

using namespace mx::ed3k;
using namespace Qt::StringLiterals;

static QByteArray hx(const char *s) { return QByteArray::fromHex(s); }
static const char kPub[] = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
static const char kSeed[] = "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";
static const char kBunny[] = "85e05527994aca8fb2fad683b8bf44e0";      // the keyword "bunny"

struct ZFix { const char *kind; int n; const char *hex; };
static const ZFix kZ[] = {
#include "zstd_fixtures.inc"
};
static QByteArray zData(const QByteArray &kind, int n)
{
    QByteArray o;
    quint32 x = 1;
    for (int i = 0; i < n; ++i) {
        x = (x * 1103515245u + 12345u) & 0x7fffffffu;
        if (kind == "text") o += "etaoin shrdlu ubuntu debian bunny "[(x >> 16) % 34];
        else if (kind == "rep") o += (i % 1000) < 900 ? char((i / 7) % 5 + 65) : char(x >> 16);
        else if (kind == "rand") o += char(x >> 16);
        else o += char(0);
    }
    return o;
}
static QByteArray pattern(qint64 n)
{
    QByteArray b(n, 0);
    for (qint64 i = 0; i < n; ++i) b[i] = char((i / 256) % 251);
    return b;
}
static QByteArray valuesOf(const QByteArray &d)
{
    QByteArray v;
    for (qint64 i = 0; i < blockCount(d.size()); ++i)
        v += mx::hash::Blake3::subtreeCv(QByteArrayView(d).sliced(i * kBlock, blockLength(d.size(), i)), quint64(i) * 256);
    return v;
}

class TstEd3kVectors : public QObject {
    Q_OBJECT
private slots:
    void identity()
    {
        const auto id = Identity::fromSeed(hx(kSeed));
        QVERIFY(id);
        QCOMPARE(id->publicKey(), hx(kPub));
        QCOMPARE(id->seed(), hx(kSeed));
        QCOMPARE(id->nodeId().toHex(), QByteArray("cf617f4479e97358c9d31741900a90ae"));
        QCOMPARE(obfIdOf(id->nodeId()).toHex(), QByteArray("cf617f4479e97358c9d31741"));
        QCOMPARE(ed2kUserHash(id->nodeId()).toHex(), QByteArray("cf617f44790ee97358c9d31741c16f2e"));
        QCOMPARE(nodeIdFromUserHash(hx("cf617f44790ee97358c9d31741c16f2e")), obfIdOf(id->nodeId()));
        QVERIFY(nodeIdFromUserHash(hx("cf617f44790ee97358c9d31741c16f2f")).isEmpty());
        QVERIFY(!Identity::fromSeed("short"));
    }
    void routingIds()
    {
        const QByteArray id = nodeIdOf(hx(kPub));
        QCOMPARE(routingId(id, Endpoint::parse("124.31.75.21:1"), false).toHex(), QByteArray("719c3f4479e97358c9d31741900a90ae"));
        QCOMPARE(routingId(id, Endpoint::parse("21.75.31.124:1"), false).toHex(), QByteArray("5a3cef4479e97358c9d31741900a90ae"));
        QCOMPARE(crc32c(hx("200f0b15")), 0x5fbfbdb2u);
        QCOMPARE(crc32c(hx("c10733aa")), 0xa5d4344au);
        QCOMPARE(crc32c(hx("6001050812340000")), 0x32b2d72eu);
        QByteArray six(16, 0);
        six[15] = 3;
        QCOMPARE(routingId(six, Endpoint::parse("[2001:db8:1234:5678::1]:9"), false).left(3).toHex(), QByteArray("32b2d0"));
        QCOMPARE(routingId(id, Endpoint::parse("127.0.0.1:9"), true), id);       // a named network: the node ID
    }
    void words_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("words");
        QTest::addColumn<QString>("keywords");
        const auto row = [](const char *tag, const QString &n, const char *w, const char *k) {
            QTest::newRow(tag) << n << QString::fromUtf8(w) << QString::fromUtf8(k);
        };
        row("big", u"Big.Buck_Bunny (2008) [1080p].mkv"_s, "big buck bunny 2008 1080p mkv", "big buck bunny 2008 1080p");
        row("ete", u"Ça-va_ÉTÉ.MP3"_s, "ça va été mp3", "ça va été");
        row("strasse", u"Straße.ﬁnal.txt"_s, "strasse final txt", "strasse final");
        row("tokyo", u"東京地図 Tokyo Map.avi"_s, "東京 京地 地図 tokyo map avi", "東京 京地 地図 tokyo map");
        row("ext word", u"Avi.Moon.avi"_s, "avi moon", "moon");
        row("no ext", u"XY/ZW"_s, "xy zw", "xy zw");
        row("a.b", u"a.b"_s, "a b", "");
        row("dot end", u"notes."_s, "notes", "notes");
        row("long ext", u"archive.tar.backup123"_s, "archive tar backup123", "archive tar backup123");
        row("soft hyphen", u"co­op.TXT"_s, "coop txt", "coop");
        row("compose", u"été à la carte"_s, "été à la carte", "été à la carte");
        row("full width", u"ＦＵＬＬ　Ｗｉｄｔｈ"_s, "full width", "full width");
        row("istanbul", u"İstanbul"_s, "i\xCC\x87stanbul", "i\xCC\x87stanbul");
        row("half", u"x² ½"_s, "x2 1 2", "x2");
        row("dont", u"don't"_s, "don t", "don");
        row("inside", u"abc東京物def.mkv"_s, "abc 東京 京物 def mkv", "abc 東京 京物 def");
        row("run of one", u"x東y"_s, "x 東 y", "東");
        row("kana", u"ｶﾞｰﾄﾞ"_s, "ガー ード", "ガー ード");
        row("unspaced ext", u"映画.日本語"_s, "映画 日本 本語", "映画");
        row("mixed ext", u"ab.x日本"_s, "ab x 日本", "ab");
        row("thai", u"น้ำ"_s, "\xE0\xB8\x99\xE0\xB9\x89 \xE0\xB9\x89\xE0\xB9\x8D \xE0\xB9\x8D\xE0\xB8\xB2",
            "\xE0\xB8\x99\xE0\xB9\x89 \xE0\xB9\x89\xE0\xB9\x8D \xE0\xB9\x8D\xE0\xB8\xB2");
        row("joiner in ext", u"song.m\u200Dp3"_s, "song mp3", "song");       // Cf goes before the extension is taken
    }
    void words()
    {
        QFETCH(QString, name);
        QFETCH(QString, words);
        QFETCH(QString, keywords);
        const NameWords w = nameWords(name);
        QCOMPARE(w.words.join(' '), words);
        QCOMPARE(w.keywords.join(' '), keywords);
    }
    void targets()
    {
        QCOMPARE(keywordTarget("sleep").toHex(), QByteArray("f797b920611f6bebcb89cad846086177"));
        QCOMPARE(keywordTarget(u"東京"_s).toHex(), QByteArray("988b051341ac734878ffb07e7c97c1d9"));
        QCOMPARE(keywordTarget("love").toHex(), QByteArray("941e0056ab2573fb531870cd5030f4a6"));
        QCOMPARE(keywordTarget("song").toHex(), QByteArray("54131643138c0268b4bfb1e72bbab2dc"));
        const QByteArray root = mx::hash::Blake3::hash("ed3k test vector");
        QCOMPARE(root.toHex(), QByteArray("453b9482e0d4f14e084be18f10b4b16b0f61bfa2ffae0f6e48fc4a0e9bc3e394"));
        QCOMPARE(fileTarget(root).toHex(), QByteArray("453b9482e0d4f14e084be18f10b4b16b"));
        QStringList rest;
        QCOMPARE(searchKeyword("Big Buck of Bunny", &rest), QString("bunny"));
        QCOMPARE(rest, QStringList({"big", "buck", "of"}));
        QCOMPARE(publishKeywords("of.big.mkv"), QStringList("big"));
        QCOMPARE(publishKeywords("XY/ZW"), QStringList({"xy", "zw"}));
    }
    void signedRecord()
    {
        const auto id = Identity::fromSeed(hx(kSeed));
        RecordMsg rec;
        rec.expires = 1791936000;
        rec.file.emplace();
        rec.file->root = mx::hash::Blake3::hash("ed3k test vector");
        rec.file->size = 16;
        rec.file->name = "Big.Buck_Bunny (2008) [1080p].mkv";
        const QByteArray body = rec.encode();
        QCOMPARE(body.toHex(), QByteArray("08808cbbd60612470a20453b9482e0d4f14e084be18f10b4b16b0f61bfa2ffae0f6e48fc4a0e9bc3"
                                          "e39410101a214269672e4275636b5f42756e6e7920283230303829205b31303830705d2e6d6b76"));
        const QByteArray sig = id->sign(signedInput(Kind::Keyword, hx(kBunny), body));
        QCOMPARE(sig.toHex(), QByteArray("5fbdcbdcf46e6cabe50f323f87983ea4d372d1f3f74e47d68fc52374f29eb689"
                                         "6b62a4634129931629e30bf6e6d68d762b9f20291630c774cf0c785196199e02"));
        SignedMsg s;
        s.body = body;
        s.sigs = {{1, sig}};
        QCOMPARE(s.encode(), "\x0a\x4f" + body + hx("1a4408011240") + sig);
        const qint64 now = 1791936000 - 3600;
        RecordMsg out;
        QVERIFY(keywordRecordValid(s, hx(kBunny), 0, hx(kPub), now, true, &out));
        QCOMPARE(out.file->name, rec.file->name);
        QVERIFY(!keywordRecordValid(s, keywordTarget("big"), 0, hx(kPub), now, true, nullptr));      // signed for another word
        QVERIFY(!keywordRecordValid(s, hx(kBunny), 0, hx(kPub), now + 7200, true, nullptr));         // expired
        QVERIFY(keywordRecordValid(s, hx(kBunny), 0, hx(kPub), now - 30 * 3600, true, nullptr));     // 7 days now (10.3)
        QVERIFY(!keywordRecordValid(s, hx(kBunny), 0, hx(kPub), now - 7 * 24 * 3600 - 7200, true, nullptr));   // too far ahead
        SignedMsg bad = s;
        bad.sigs = {{0, sig}};
        QVERIFY(!signatureValid(bad, Kind::Keyword, hx(kBunny), hx(kPub)));
        bad.sigs = {{1, sig}, {1, sig}};
        QVERIFY(!signatureValid(bad, Kind::Keyword, hx(kBunny), hx(kPub)));
        bad.sigs = {{1, sig}, {7, "another algorithm"}};
        QVERIFY(signatureValid(bad, Kind::Keyword, hx(kBunny), hx(kPub)));
    }
    // "Hoster proxy" (added at 334c62b): the PROXY target of a host name and the signed ad a storing node checks
    void proxyAd()
    {
        const QByteArray target = H("ed3k v1 proxy", QByteArray("example.com"), 16);
        QCOMPARE(target.toHex(), QByteArray("5237c9f9b9485e7fe17dbc339f4841fe"));
        SignedMsg s;
        QVERIFY(s.parse(hx("0a2808808cbbd60672200a0b6578616d706c652e636f6d10c08db70118808080800420808080802828011a4408011240"
                           "b9c5229c319c0d3e7c06ce7ebd3c101abe2e850d61e273c53886f8f4f117e7135ad4fe1468aeb5514b88c84e7a5d5101"
                           "7ee134a3663752776aa07f885ae09703")));
        QCOMPARE(s.body.toHex(), QByteArray("08808cbbd60672200a0b6578616d706c652e636f6d10c08db7011880808080042080808080282801"));
        QCOMPARE(signedSize(s), 112);
        QVERIFY(signatureValid(s, Kind::Proxy, target, hx(kPub)));
        QVERIFY(!signatureValid(s, Kind::Svc, target, hx(kPub)));
        ProxyAdRec ad;
        QVERIFY(ad.parse(hx("0a0b6578616d706c652e636f6d10c08db7011880808080042080808080282801")));
        QCOMPARE(ad.host, QString("example.com"));
    }
    void rejectedSignatures()
    {
        // For each of these the bare equation holds (made with an independent Ed25519): only the checks of
        // 10.7 refuse S + L, R of small order, R not canonical, A of small order, A not canonical.
        const QByteArray body = hx("08808cbbd60612470a20453b9482e0d4f14e084be18f10b4b16b0f61bfa2ffae0f6e48fc4a0e9bc3"
                                   "e39410101a214269672e4275636b5f42756e6e7920283230303829205b31303830705d2e6d6b76");
        const QByteArray in = signedInput(Kind::Keyword, hx(kBunny), body);
        QVERIFY(verifyStrict(hx(kPub), in, hx("5fbdcbdcf46e6cabe50f323f87983ea4d372d1f3f74e47d68fc52374f29eb689"
                                              "6b62a4634129931629e30bf6e6d68d762b9f20291630c774cf0c785196199e02")));
        const char *bad[][2] = {
            {"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
             "5fbdcbdcf46e6cabe50f323f87983ea4d372d1f3f74e47d68fc52374f29eb68958369ac05b8ca56eff7f0399c5d06c8b2b9f20291630c774cf0c785196199e12"},
            {"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
             "01000000000000000000000000000000000000000000000000000000000000004dc1a429f5a44c236dea2cca2628ffe6ff43a66caa7e43a4e7583c7a592bc907"},
            {"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
             "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7fabc3f4e4d34d774baf34829ce67cea3c938c680a343bf17b4747445ecede4c0c"},
            {"c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a",
             "58666666666666666666666666666666666666666666666666666666666666660100000000000000000000000000000000000000000000000000000000000000"},
            {"edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
             "c9a3f86aae465f0e56513864510f3997561fa2c9e85ea21dc2292309f3cd60220200000000000000000000000000000000000000000000000000000000000000"},
        };
        for (const auto &b : bad) QVERIFY2(!verifyStrict(hx(b[0]), in, hx(b[1])), b[1]);
        // spec 334c62b, 4.1: the same key checks for a peer's raw key in the handshake
        QVERIFY(strictPublicKey(hx(kPub)));
        QVERIFY(!strictPublicKey(hx(bad[3][0])));      // of small order
        QVERIFY(!strictPublicKey(hx(bad[4][0])));      // not canonical
        QVERIFY(!strictPublicKey(hx(kPub).left(31)));
    }
    void hashTree()
    {
        const QByteArray f5 = pattern(5 * kBlock), v5 = valuesOf(f5);
        QCOMPARE(v5.mid(0, 32).toHex(), QByteArray("55fa1e24fe29ec733b4284907b56f6edbd29953e05ddeda395c1884a29c4f629"));
        QCOMPARE(v5.mid(128, 32).toHex(), QByteArray("ef30e2d4dcfd7ba4a87bd65cb623dec592128ef71fe9f249c8e6c9d9fa362454"));
        const HashTree t5(v5);
        QCOMPARE(t5.root().toHex(), QByteArray("103f4e723c6f36531b9d0be6e48c8c9187dfd7a6f98917a9ca878b43bc52859b"));
        QCOMPARE(t5.proof(1, 3), v5.mid(0, 32) + v5.mid(128, 32));
        const struct { qint64 size; const char *root; } more[] = {
            {262145, "fad1c29152879b677f8ca0b2f7cae5a934bc0ebfb5ee642095723f09e5caa752"},
            {1311720, "366dcda67caf63f9543a3f491264b7d5940cffbda5cae4545e3c8b60b4e1f07c"},
            {1835008, "9d4d65ac18d289c0d8e9ef167f9b617c597e4b5ecf33c8694c66eb18ff716850"},
            {23 * kBlock + 5000, nullptr},
        };
        for (const auto &m : more) {
            const QByteArray f = pattern(m.size), root = mx::hash::Blake3::hash(f);
            if (m.root) QCOMPARE(root.toHex(), QByteArray(m.root));
            const HashTree t(valuesOf(f));
            QCOMPARE(t.root(), root);
            const qint64 n = t.blocks();
            for (qint64 a = 0; a < n; ++a) {
                for (qint64 c = 1; a + c <= n; ++c) {
                    QByteArray v = t.values(a, c), p = t.proof(a, c);
                    QVERIFY(verifyValues(root, m.size, a, v, p));
                    QVERIFY(!verifyValues(root, m.size, a, v, p + QByteArray(32, 1)));
                    QVERIFY(p.isEmpty() || !verifyValues(root, m.size, a, v, p.left(p.size() - 32)));
                    v[int(a + c) % v.size()] = char(v[int(a + c) % v.size()] ^ 1);
                    QVERIFY(!verifyValues(root, m.size, a, v, p));
                }
                const QByteArrayView block = QByteArrayView(f).sliced(a * kBlock, blockLength(f.size(), a));
                QVERIFY(verifyBlock(root, m.size, a, block, t.values(a, 1)));
                QVERIFY(!verifyBlock(root, m.size, a, block.chopped(1), t.values(a, 1)));
            }
        }
        const HashTree t7(valuesOf(pattern(1835008)));
        QCOMPARE(t7.proof(6, 1).toHex(), QByteArray("355174190d08ecb96bc7fc429f2cea030a7a5b317916fa22edf322e1a2026726"
                                                    "4fc7bcf5a5e19a22ea31568aedf995deb92e6958fccbbe9a321a5bab2ab3229c"));
        const QByteArray one = pattern(100000);
        QCOMPARE(mx::hash::Blake3::hash(one).toHex(), QByteArray("f3eadfdb1a885faeaf4de1e409a3bc50ad12c2f6f9264014b208d4ed87233318"));
        QVERIFY(verifyBlock(mx::hash::Blake3::hash(one), one.size(), 0, one, {}));
    }
    void zstdFrames()
    {
        for (const ZFix &z : kZ) {
            QByteArray out;
            const QByteArray in = hx(z.hex), want = zData(z.kind, z.n);
            QVERIFY2(zstdDecode(in, 1024 * 1024, &out), qPrintable(QString("%1 %2").arg(z.kind).arg(z.n)));
            QCOMPARE(out, want);
            QVERIFY(!zstdDecode(in, z.n - 1, &out));                  // an output limit is kept
            QVERIFY(!zstdDecode(in + 'x', 1024 * 1024, &out));        // exactly one frame
        }
    }
    // tests/vectors-v1.md at d674522 (unchanged since 334c62b), "zstd (5.3 and 12.3)": the libzstd frame, the hand-built frames read with a
    // limit of 1 MiB (the checksum is verified, not only its length), and a Block's `plain` 16, 15, 17
    void zstdVectors()
    {
        const QByteArray sample = hx("6564336b207465737420766563746f72");     // the sample file, 16 B
        QByteArray out;
        QVERIFY(zstdDecode(hx("0000bd0000806564336b207465737420766563746f720100daa47309"), 1024 * 1024, &out));
        QCOMPARE(out, sample.repeated(8));
        // third audit (minor): a block is at most min(window, 128 KiB) (RFC 8878): an RLE block of 2,048 bytes under
        // a window of 1 KiB is refused, one of 1,024 taken
        const auto rleUnder1k = [](int n) {
            QByteArray f("\x00\x00", 2);              // no content size, not single segment; window 1 KiB
            const quint32 h = 1 | 1 << 1 | quint32(n) << 3;
            f += char(h);
            f += char(h >> 8);
            f += char(h >> 16);
            f += 'z';
            return f;
        };
        QVERIFY(!zstdDecode(rleUnder1k(2048), 1024 * 1024, &out));
        QVERIFY(zstdDecode(rleUnder1k(1024), 1024 * 1024, &out));
        QCOMPARE(out, QByteArray(1024, 'z'));
        struct Case { const char *name, *frame; QByteArray want; };
        const QList<Case> ok = {
            {"raw block", "00008100006564336b207465737420766563746f72", sample},
            {"RLE block", "000003020061", QByteArray(64, 'a')},
            {"content size and checksum", "24108100006564336b207465737420766563746f72d4f3d754", sample},
            {"dictionary ID 0 written", "0100008100006564336b207465737420766563746f72", sample},
            {"window 1 MiB", "00508100006564336b207465737420766563746f72", sample},
        };
        for (const Case &c : ok) {
            QVERIFY2(zstdDecode(hx(c.frame), 1024 * 1024, &out), c.name);
            QCOMPARE(out, c.want);
            QCOMPARE(mx::hash::Blake3::hash(out).left(8).toHex(), c.want == sample ? QByteArray("453b9482e0d4f14e")
                                                                                   : QByteArray("472c51290d607f10"));
        }
        const QList<const char *> bad = {
            "28b52ffd00008100006564336b207465737420766563746f72",        // magic first: reserved bit 3 of 28
            "00588100006564336b207465737420766563746f72",                // window 2 MiB
            "0100018100006564336b207465737420766563746f72",              // dictionary ID 1
            "00008100006564336b207465737420766563746f7200",              // a byte after the frame
            "24108100006564336b207465737420766563746f72d5f3d754",        // bad checksum
            "0050020010610200106102001061020010610200106102001061020010610200106103001061",   // output > 1 MiB
        };
        for (const char *f : bad) QVERIFY2(!zstdDecode(hx(f), 1024 * 1024, &out), f);
        QCOMPARE(zstdDictionaryId(hx("0100018100006564336b207465737420766563746f72")), 1);   // UNSUPPORTED, not MALFORMED
        // as a Block (12.3) with `plain`: decoded with that limit, the output exactly that long (ed3k_source.cpp)
        const QByteArray raw = hx("00008100006564336b207465737420766563746f72");
        const auto block = [&](quint32 plain) { return zstdDecode(raw, plain, &out) && out.size() == qsizetype(plain); };
        QVERIFY(block(16));
        QCOMPARE(out, sample);
        QVERIFY(!block(15));
        QVERIFY(!block(17));
    }

    // fix round, 1: the frames this client writes (runs as RLE blocks, the rest raw) are read back exactly, in the
    // profile (no magic, window 1 MiB, blocks of at most 128 KiB), and a frame only where it is smaller
    void zstdRunsWritten()
    {
        QByteArray out;
        const QByteArray mixed = QByteArray("\x52\x80\x08", 3) + QByteArray(200000, '\x03') + QByteArray("tail", 4)
                                 + QByteArray(31, 'x') + QByteArray(300000, '\0');
        for (const QByteArray &in : {QByteArray(), QByteArray("ed3k"), QByteArray(64, 'a'), QByteArray(131073, 'b'), mixed,
                                     QByteArray(QByteArray(1000, '\x7f') + QByteArray(1000, '\x7e'))}) {
            const QByteArray z = zstdEncodeRuns(in);
            QCOMPARE(z.left(2), QByteArray("\x00\x50", 2));
            QVERIFY(zstdDecode(z, 1024 * 1024, &out));
            QCOMPARE(out, in);
        }
        QVERIFY(zstdEncodeRuns(mixed).size() < 100);
        QCOMPARE(zstdEncodeRuns(QByteArray(64, 'a')).toHex(), QByteArray("005003020061"));   // one RLE block, the last
        // a frame: compressed (tag bit 0) only where smaller
        FrameReader r;
        r.feed(packedFrame(Msg::KadAnswer, mixed));
        r.feed(packedFrame(Msg::KadAnswer, QByteArray("short")));
        int t = 0;
        QByteArray body;
        QCOMPARE(r.next(&t, &body), FrameReader::Frame);
        QCOMPARE(body, mixed);
        QCOMPARE(r.next(&t, &body), FrameReader::Frame);
        QCOMPARE(body, QByteArray("short"));
        QVERIFY(quint8(packedFrame(Msg::KadAnswer, mixed)[0]) & 1);
        QCOMPARE(packedFrame(Msg::KadAnswer, QByteArray("short")), frame(Msg::KadAnswer, QByteArray("short")));
    }

    // vectors-v1.md at d674522 (unchanged since 334c62b), "optional at its default": a Sealed with epoch 0 keeps the field, without epoch not
    void sealedEpochZero()
    {
        SealedRec x;
        x.seq = 1;
        x.data = hx("000102030405060708090a0b4b46892aec177c4e899469bc090717d73a839ec628637b6a192d801b9ffa86e13c4abac4e5d896aed73c8da8");
        QCOMPARE(x.encode(), hx("0801123800010203040506070809" "0a0b4b46892aec177c4e899469bc090717d73a839ec628637b6a192d801b9ffa86e13c4abac4e5d896aed73c8da8"));
        x.epoch = 0;
        QCOMPARE(x.encode().toHex(), QByteArray("08011238000102030405060708090a0b4b46892aec177c4e899469bc090717d73a839ec628637b6a192d801b9ffa86e1"
                                                "3c4abac4e5d896aed73c8da81800"));
        SealedRec y;
        QVERIFY(y.parse(x.encode()));
        QCOMPARE(y.epoch, std::optional<quint64>(0));
    }

    void hostileInput()
    {
        // cut and damaged input: no crash, no endless loop (run this with an address sanitizer too)
        quint32 x = 99;
        const auto rnd = [&x](quint32 n) { x = x * 1664525 + 1013904223; return (x >> 8) % n; };
        QByteArray out;
        for (const ZFix &z : kZ) {
            const QByteArray in = hx(z.hex);
            for (int i = 0; i < qMin<int>(in.size(), 400); ++i) QVERIFY(!zstdDecode(in.left(i), 1024 * 1024, &out));
            for (int i = 0; i < 1500; ++i) {
                QByteArray m = in;
                for (int k = 0; k < 3; ++k) m[rnd(m.size())] = char(rnd(256));
                zstdDecode(m, 1024 * 1024, &out);
            }
        }
        KadRequestMsg kr;
        kr.target = QByteArray(16, 'a');
        kr.store.emplace();
        kr.store->source.emplace();
        kr.store->fileNames << "big buck bunny.mkv";
        kr.search.emplace();
        kr.search->all << "big";
        KadAnswerMsg ka;
        ka.results = {1, 2, 3};
        ka.keys << QByteArray(32, 'k');
        ka.files << SignedMsg{"body", 0, {{1, QByteArray(64, 's')}}};
        FileStatusMsg fs;
        fs.have = QByteArray("\xff\x0f");
        fs.rank = 0;
        const QList<QByteArray> seeds = {kr.encode(), ka.encode(), fs.encode()};
        for (int i = 0; i < 60000; ++i) {
            QByteArray m = seeds[i % 3];
            for (int k = rnd(4); k >= 0; --k) m[rnd(m.size())] = char(rnd(256));
            if (rnd(4) == 0) m.truncate(rnd(m.size()));
            KadRequestMsg a; a.parse(m);
            KadAnswerMsg b; b.parse(m);
            FileStatusMsg c; c.parse(m);
            RecordMsg d; d.parse(m);
            HelloMsg e; e.parse(m);
            BlockRequestMsg f; f.parse(m);
            PunchMsg g; g.parse(m);
        }
        QByteArray groups;                                            // very many groups: skipped without recursion
        for (int i = 0; i < 400000; ++i) groups += "\x7b\x7c";
        HelloMsg h;
        QVERIFY(h.parse(groups));
        QVERIFY(!h.parse(QByteArray(100, 0x7b)));
        QVERIFY(!h.parse(hx("12ff")) && !h.parse(hx("1203ff")) && !h.parse(hx("1201ff")));
    }
    void frames()
    {
        FrameReader r;
        int type = 0;
        QByteArray body;
        const QByteArray f = frame(Msg::Hello, "hello") + frame(Msg::BadBlock, QByteArray(300, 'b')) + "raw";
        for (const char c : f) r.feed(QByteArrayView(&c, 1));
        QCOMPARE(r.next(&type, &body), FrameReader::Frame);
        QCOMPARE(type, 1);
        QCOMPARE(body, QByteArray("hello"));
        QCOMPARE(r.next(&type, &body), FrameReader::Frame);
        QCOMPARE(type, 38);
        QCOMPARE(r.takeRaw(99), QByteArray("raw"));
        QCOMPARE(r.next(&type, &body), FrameReader::NeedMore);
        r.feed(hx("02ffffff7f"));                                     // a body over 1 MiB
        QCOMPARE(r.next(&type, &body), FrameReader::BadHeader);
        FrameReader z;
        z.feed(hx("0300"));                                           // "compressed", but no zstd frame
        QCOMPARE(z.next(&type, &body), FrameReader::Malformed);
        FrameReader v;
        v.feed(QByteArray(11, char(0x80)));
        QCOMPARE(v.next(&type, &body), FrameReader::BadHeader);
        // a zstd frame naming dictionary 7, which this client lacks: UNSUPPORTED, not MALFORMED (5.3)
        FrameReader d;
        d.feed(hx("030aa10703000000") + hx("1b000061"));
        QCOMPARE(d.next(&type, &body), FrameReader::Unsupported);
        // what is left when the peer half-closed (5.1, 5.2)
        FrameReader e;
        QCOMPARE(e.ended(), FrameReader::NeedMore);                   // nothing: the exchange failed
        e.feed(hx("0a"));
        QCOMPARE(e.next(&type, &body), FrameReader::NeedMore);
        QCOMPARE(e.ended(), FrameReader::BadHeader);                  // inside a header
        e.feed(hx("80"));
        QCOMPARE(e.ended(), FrameReader::BadHeader);                  // a len varint cut short
        FrameReader g;
        g.feed(hx("0a05616263"));
        QCOMPARE(g.next(&type, &body), FrameReader::NeedMore);
        QCOMPARE(g.ended(), FrameReader::Malformed);                  // a body longer than the bytes left
        // Hello.agent: at most 64 bytes, cut at whole characters
        const QString name = QString(30, QChar(0x00e9)) + QString::fromUtf8("\xf0\x9f\x98\x80") + "x";
        QCOMPARE(Node::utf8Prefix(name, 64).toUtf8().size(), 64);
        QCOMPARE(Node::utf8Prefix(name, 63), QString(30, QChar(0x00e9)));   // the 4-byte character does not fit
        QCOMPARE(Node::utf8Prefix("abc", 64), QString("abc"));
    }
    void addresses()
    {
        for (const char *a : {"10.1.2.3", "192.168.1.1", "127.0.0.1", "169.254.1.1", "172.31.0.1"}) {
            const Endpoint e = Endpoint::parse(QString(a) + ":80");
            QVERIFY(isPrivate(e) && !acceptable(e, false) && acceptable(e, true));
        }
        for (const char *a : {"0.1.2.3", "100.64.0.1", "192.0.2.1", "198.51.100.7", "203.0.113.5", "224.0.0.1", "255.255.255.255"})
            QVERIFY(!acceptable(Endpoint::parse(QString(a) + ":80"), true));
        QVERIFY(acceptable(Endpoint::parse("8.8.4.4:80"), false));
        for (const char *a : {"::1", "fe80::1", "fd00::1"}) QVERIFY(isPrivate(Endpoint::parse(QString("[%1]:80").arg(a))));
        for (const char *a : {"2001:db8::1", "2002::1", "2001::1", "64:ff9b::1", "4000::1", "ff02::1", "3fff::1", "::",
                              "2001:20::1", "2001:3f::1", "fe80::1"})   // spec 334c62b: ORCHIDv2, DRIP; link-local never
            QVERIFY2(!acceptable(Endpoint::parse(QString("[%1]:80").arg(a)), true), a);
        QVERIFY(acceptable(Endpoint::parse("[2a00:1450::1]:80"), false));
        for (const char *t : {"1.2.3.4", "1.2.3.4:0", "1.2.3.4:99999", "1.2.3:4", "::1:80", "[1.2.3.4]:80", "[::ffff:1.2.3.4]:80", "1.2.3.4:+5"})
            QVERIFY2(!Endpoint::parse(t).isValid(), t);
        const Endpoint e = Endpoint::parse("1.2.3.4:4662");
        QCOMPARE(Endpoint::fromWire(e.wire()), e);
        QCOMPARE(e.wire().toHex(), QByteArray("010203041236"));
    }
};

QTEST_GUILESS_MAIN(TstEd3kVectors)
#include "tst_ed3k_vectors.moc"

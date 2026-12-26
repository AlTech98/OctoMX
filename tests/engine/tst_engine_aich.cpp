// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX engine tests: [aich-616] AICH recovery of an eD2k part that failed its MD4 check. With a trusted AICH root a
// source that said that root is asked for the part's recovery data, the data is checked against the root, the blocks
// of the part on the disk that match their proven hashes are kept, only the others are fetched again; the part is then
// checked by its MD4 hash as before. Without a trusted root, a source to ask or data the root proves: the whole part
// again (the behaviour before). Every row prints what was downloaded again.
#include <QtCore/QCborValue>
#include <QtCore/QElapsedTimer>
#include <QtCore/QRandomGenerator>
#include <QtCore/QThreadPool>
#include <QtCore/QtEndian>
#include <QtSql/QSqlQuery>
#include <QtTest/QTest>

#include "core/engine/part_store.h"
#include "engine_env.h"
#include "mx/trash.h"
#include "mxhash/aich.h"
#include "mxhash/ed2k.h"

using namespace mx;
using namespace mx::etest;
using mx::hash::AichHasher;

namespace {
constexpr qint64 P = hash::Ed2kHasher::PartSize;
constexpr qint64 B = AichHasher::BlockSize;

// the AICH tree of a file: its root, every part's hash, every part's block hashes
struct AichTree {
    QByteArray root;
    QList<QByteArray> parts;
    QList<QList<QByteArray>> blocks;
};

QList<QList<QByteArray>> splitBlocks(qint64 size, const QList<QByteArray> &all)
{
    QList<QList<QByteArray>> out;
    qsizetype at = 0;
    for (qint64 s = 0; s < qMax<qint64>(size, 1); s += P) {
        const qint64 n = (qMin(P, size - s) + B - 1) / B;
        out << all.mid(at, n);
        at += n;
    }
    return out;
}

AichTree aichOf(const QByteArray &data)
{
    AichHasher a;
    a.update(data);
    AichTree t;
    t.root = a.finish();
    t.parts = a.partHashes();
    t.blocks = splitBlocks(data.size(), a.blockHashes());
    return t;
}

// what an honest eMule client answers for `part` (AichHasher::partRecoveryData is byte-for-byte eMule's, 6.15
// revAichWireEmule), as RangeSource::askAichRecovery delivers it: 4-byte big-endian identifier + 20-byte hash
QList<QByteArray> entriesOf(qint64 size, qint64 part, const AichTree &t)
{
    QByteArray root;
    const QList<AichHasher::RecoveryHash> rec = AichHasher::partRecoveryData(size, part, t.parts, t.blocks.value(part), &root);
    QList<QByteArray> out;
    for (const AichHasher::RecoveryHash &r : rec) {
        QByteArray e(4, '\0');
        qToBigEndian<quint32>(r.ident, e.data());
        out << e + r.hash;
    }
    return out;
}

DownloadRequest req(const QString &name, qint64 size, const FileHashes &h, const QList<SearchSource> &src)
{
    DownloadRequest r;
    r.name = name;
    r.size = size;
    r.hashes = h;
    r.sources = src;
    return r;
}

qint64 served(TestPlugin *p)
{
    qint64 n = 0;
    for (const auto &s : p->stats) n += s->served;
    return n;
}

struct SrcInfo { bool banned = false; int strikes = 0; };
SrcInfo srcInfo(const QVariantMap &dbg, const QString &needle)
{
    SrcInfo r;
    for (const QVariant &v : dbg.value(QStringLiteral("sources")).toList()) {
        const QVariantMap m = v.toMap();
        if (!m.value(QStringLiteral("key")).toString().contains(needle)) continue;
        r.banned = m.value(QStringLiteral("banned")).toBool();
        r.strikes = m.value(QStringLiteral("strikes")).toInt();
    }
    return r;
}

QList<qint64> asked(TestPlugin *p, const QString &uri)
{
    QList<qint64> out;
    for (const auto &s : p->stats) if (s->uri == uri) out += s->aichAsked;
    return out;
}

// [aich-616] macfix change what a source does from now on (its open connection and its next opening) once the test has
// seen what it waits for, so that no timer decides the order of what a row needs; availability: tell the download
void changeSource(TestPlugin *p, const QString &uri, const std::function<void(SourceConfig &)> &f, bool availability)
{
    f(p->configs[uri]);
    const QSet<TestSource *> live = TestSource::alive;
    for (TestSource *src : live) {
        if (!TestSource::alive.contains(src) || src->descriptor().uri != uri) continue;
        f(src->cfg);
        if (availability) emit src->availabilityChanged();
    }
}

// MX_AICH_RED=1: the rows run with recovery switched off (aichMaxAsks 0: the behaviour before 6.16) and must fail
bool redRun() { return qEnvironmentVariableIntValue("MX_AICH_RED") == 1; }

void tune(Env &env)
{
    env.tuning.aichWaitMs = 2500;
    env.tuning.aichConnectWaitMs = 4000;   // [aich-616] r2
    env.tuning.aichAnswerMs = 3000;
    if (redRun()) env.tuning.aichMaxAsks = 0;
}

void report(const char *row, qint64 size, qint64 total, const QVariantMap &dbg)
{
    qInfo("%s: %lld bytes served for a %lld-byte file: %lld downloaded again; unit failures %d, AICH recoveries %d, kept %lld, "
          "fetched again by AICH %lld, recovery data not proven from %d source(s), AICH off %d",
          row, total, size, total - size, dbg.value(QStringLiteral("unitFailures")).toInt(), dbg.value(QStringLiteral("aichRecoveries")).toInt(),
          dbg.value(QStringLiteral("aichKeptBytes")).toLongLong(), dbg.value(QStringLiteral("aichRefetchBytes")).toLongLong(),
          dbg.value(QStringLiteral("aichBadFrom")).toInt(), int(dbg.value(QStringLiteral("aichOff")).toBool()));
}
} // namespace

class TstEngineAich : public QObject {
    Q_OBJECT
    void revR3PartialHolderStruck(bool withRoot);   // [rev-aich-616] r3 reviewer
private slots:
    void initTestCase() { QVERIFY2(trash::redirected(), "MX_OS_ROOT must point into the build tree"); }
    void oneBadBlock();
    void severalBadBlocks();
    void noTrustedRoot();
    void answerNotProven();
    void hostileOversizedAnswer();
    void noSourceCanAnswer();
    void lastShortPart();
    void singlePartFile();
    void mostlyBadSenderBanned();
    void otherNetworkSentTheBadBlock();
    void wrongRootNeverKeepsWrongBytes();
    void restartWhileWaiting();
    void pauseWhileWaiting();
    void restartAfterRecovery();
    void above4GiB();
    void frozenPartStore();
    void revWrongRootPoisonerBansHonest();   // [rev-aich-616] reviewer
    void revPoisonerEveryPart();             // [rev-aich-616] reviewer
    void revKillInsideRecovery();            // [rev-aich-616] reviewer
    void revOnlySourceAlwaysBad();           // [rev-aich-616] reviewer
    void revR2OwnerTimesOutDeliversLate();   // [rev-aich-616] r2 reviewer
    void revR2PoisonerRepoisonsRefetch();    // [rev-aich-616] r2 reviewer
    void keptFailMixedSenders();             // [aich-616] r3
    void staleKeptMark();
    void keptBlocksFailAgain();              // [aich-616] r2
    void staleAichState();                   // [aich-616] r2
    void revR3CandidateBannedThroughWrongRoot();   // [rev-aich-616] r3 reviewer
    void revR3LiarAloneHolderSwitchesOff();        // [rev-aich-616] r3 reviewer
    void revR3PartialHolderNoAich();               // [rev-aich-616] r3 reviewer
    void revR3Fuzz();                              // [rev-aich-616] r3 reviewer
    void strikeRaceHonestNotBanned();        // [aich-616] r4
    void strikeRaceWithoutRoot();
    void againTwoSendersNobodyBanned();
    void revR4OffThenOneTransferError();     // [rev-aich-616] r4 reviewer
};

namespace {
// one eD2k source that sends `corrupt` wrong the first time; with `root` the download trusts that AICH root
struct OneSource {
    Env env;
    TestPlugin *ed = nullptr;
    QByteArray data;
    AichTree tree;
    SourceConfig cfg;
    QString uri = QStringLiteral("ed2k://alice");
    explicit OneSource(const QString &name, qint64 size, quint32 seed) : env(name)
    {
        tune(env);
        ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
        data = randomBytes(size, seed);
        tree = aichOf(data);
        ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
        cfg.data = data;
        cfg.bytesPerSec = 32 << 20;
        cfg.pref = 1 << 20;
        cfg.corruptOnce = true;
        cfg.aichRoot = tree.root;
        const qint64 sz = size;
        const AichTree t = tree;
        cfg.aichAnswer = [sz, t](qint64 part) { return entriesOf(sz, part, t); };
    }
    QString start(bool trustRoot)
    {
        const SearchSource s = ed->addSource(uri, cfg, QStringLiteral("alice"));
        env.engineUp();
        FileHashes h = hashesOf(data, 2);
        if (trustRoot) h.aich = tree.root;   // as an ed2k link's h=: trusted at once
        return env.engine->download(req(QStringLiteral("Sample Show - Episode 7.bin"), data.size(), h, {s}));
    }
};
} // namespace

// one bad block in part 1: that block is fetched again, the rest of the part is kept
void TstEngineAich::oneBadBlock()
{
    OneSource o(QStringLiteral("aich-one"), 3 * P + 4321, 6161);
    o.cfg.corrupt = {{P + 3 * B + 100, P + 3 * B + 200}};
    const QString id = o.start(true);
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("one bad block", o.data.size(), total, dbg);
    QCOMPARE(asked(o.ed, o.uri), QList<qint64>{1});
    QCOMPARE(dbg.value(QStringLiteral("aichRecoveries")).toInt(), 1);
    QCOMPARE(dbg.value(QStringLiteral("aichRefetchBytes")).toLongLong(), B);
    QCOMPARE(dbg.value(QStringLiteral("aichKeptBytes")).toLongLong(), P - B);
    QCOMPARE(total - o.data.size(), B);
    // its strike for the part stays; one bad block of 158 right ones is below eMule's 32%: not banned
    QTest::qWait(300);
    const SrcInfo a = srcInfo(o.env.engine->debugInfo(id), QStringLiteral("alice"));
    QVERIFY(!a.banned);
    QCOMPARE(a.strikes, 1);
}

// three bad blocks: those three again
void TstEngineAich::severalBadBlocks()
{
    OneSource o(QStringLiteral("aich-several"), 3 * P + 4321, 6162);
    o.cfg.corrupt = {{P + 10, P + 20}, {P + 20 * B + 5, P + 20 * B + 6}, {2 * P - 30, 2 * P - 10}};   // blocks 0, 20 and 52 (short)
    const QString id = o.start(true);
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("several bad blocks", o.data.size(), total, dbg);
    const qint64 lastBlock = P - 52 * B;   // 143 360
    QCOMPARE(dbg.value(QStringLiteral("aichRefetchBytes")).toLongLong(), 2 * B + lastBlock);
    QCOMPARE(total - o.data.size(), 2 * B + lastBlock);
    QTest::qWait(300);
    QVERIFY(!srcInfo(o.env.engine->debugInfo(id), QStringLiteral("alice")).banned);
}

// a sender of many bad blocks: 16 of the 31 blocks of a one-part file. eMule's count: 16 bad blocks against its 15
// right ones and the 16 it sends again, 16 / 47 = 34%, above 32%: banned once the part verifies (with 12 bad blocks,
// 12 / 43 = 28%, it would not be). The recovery keeps the 15 right ones
void TstEngineAich::mostlyBadSenderBanned()
{
    OneSource o(QStringLiteral("aich-mostlybad"), 30 * B + 777, 6175);
    for (int k = 0; k < 16; ++k) o.cfg.corrupt << qMakePair(qint64(k) * B + 5, qint64(k) * B + 6);
    const QString id = o.start(true);
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("mostly bad sender", o.data.size(), total, dbg);
    QCOMPARE(total - o.data.size(), 16 * B);
    QTRY_VERIFY_WITH_TIMEOUT(srcInfo(o.env.engine->debugInfo(id), QStringLiteral("alice")).banned, 5000);
}

// without a trusted AICH root nobody is asked: the whole part again (the behaviour before). oldBehaviourNote: in the
// rows that fall back, the one source is banned by the black box as before 6.16 once the part verifies (its bytes
// are judged by the range it sent, one SHA-1 for the part); the bad block is in the last whole part so that the rest
// of the file is there by then
void TstEngineAich::noTrustedRoot()
{
    OneSource o(QStringLiteral("aich-noroot"), 3 * P + 4321, 6163);
    o.cfg.corrupt = {{2 * P + 3 * B + 100, 2 * P + 3 * B + 200}};   // the last whole part (see oldBehaviourNote)
    const QString id = o.start(false);
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("no trusted root", o.data.size(), total, dbg);
    QVERIFY(asked(o.ed, o.uri).isEmpty());
    QCOMPARE(dbg.value(QStringLiteral("aichRecoveries")).toInt(), 0);
    QCOMPARE(total - o.data.size(), P);
}

// recovery data the root does not prove (one sibling hash changed): not used, that source is not asked again (and not
// banned for it); a second source's data is proven and used
void TstEngineAich::answerNotProven()
{
    OneSource o(QStringLiteral("aich-notproven"), 3 * P + 4321, 6164);
    o.cfg.corrupt = {{P + 7 * B, P + 7 * B + 1}};
    o.cfg.aichRoot.clear();   // the corrupting source does not do AICH
    const qint64 sz = o.data.size();
    const AichTree t = o.tree;
    SourceConfig liar, honest;
    liar.data = honest.data = o.data;
    liar.aichRoot = honest.aichRoot = o.tree.root;
    liar.queuedMs = honest.queuedMs = 600000;   // queued: they send no data, they can be asked
    // [aich-616] r2 it said the root at once, it can be asked later: the liar is asked first, then the part waits for the
    // honest one (a source that said the root may connect). [aich-616] macfix "later" is once the liar was asked, not a
    // time: on a slow machine the part could fail after the 2.5 s the row used to give, and either could be asked first
    honest.aichAfterMs = 24 * 3600 * 1000;
    liar.aichAnswer = [sz, t](qint64 part) {
        QList<QByteArray> e = entriesOf(sz, part, t);
        e[0][10] = char(e[0][10] ^ 1);
        return e;
    };
    honest.aichAnswer = [sz, t](qint64 part) { return entriesOf(sz, part, t); };
    const SearchSource sl = o.ed->addSource(QStringLiteral("ed2k://liar"), liar, QStringLiteral("liar"));
    const SearchSource sh = o.ed->addSource(QStringLiteral("ed2k://honest"), honest, QStringLiteral("honest"));
    const SearchSource sa = o.ed->addSource(o.uri, o.cfg, QStringLiteral("alice"));
    o.env.engineUp();
    FileHashes h = hashesOf(o.data, 2);
    h.aich = o.tree.root;
    const QString id = o.env.engine->download(req(QStringLiteral("Sample Show - Episode 8.bin"), o.data.size(), h, {sa, sl, sh}));
    QTRY_VERIFY_WITH_TIMEOUT(!asked(o.ed, QStringLiteral("ed2k://liar")).isEmpty(), 60000);
    changeSource(o.ed, QStringLiteral("ed2k://honest"), [](SourceConfig &c) { c.aichAfterMs = 0; }, false);
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("answer not proven, then a proven one", o.data.size(), total, dbg);
    QCOMPARE(asked(o.ed, QStringLiteral("ed2k://liar")), QList<qint64>{1});
    QCOMPARE(asked(o.ed, QStringLiteral("ed2k://honest")), QList<qint64>{1});
    QCOMPARE(dbg.value(QStringLiteral("aichBadFrom")).toInt(), 1);
    QVERIFY(!srcInfo(dbg, QStringLiteral("liar")).banned);
    QCOMPARE(srcInfo(dbg, QStringLiteral("liar")).strikes, 0);
    QCOMPARE(dbg.value(QStringLiteral("aichRefetchBytes")).toLongLong(), B);
    QCOMPARE(total - o.data.size(), B);
}

// an answer of 600 entries (and one of a wrong entry size): refused before anything is checked; the whole part again
void TstEngineAich::hostileOversizedAnswer()
{
    OneSource o(QStringLiteral("aich-hostile"), 3 * P + 4321, 6165);
    o.cfg.corrupt = {{2 * P + 3 * B + 100, 2 * P + 3 * B + 200}};   // the last whole part (see oldBehaviourNote)
    int calls = 0;
    o.cfg.aichAnswer = [&calls](qint64) {
        ++calls;
        QList<QByteArray> e;
        for (int k = 0; k < 600; ++k) e << QByteArray(24, char(k));
        return e;
    };
    const QString id = o.start(true);
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("oversized answer", o.data.size(), total, dbg);
    QCOMPARE(calls, 1);
    QCOMPARE(dbg.value(QStringLiteral("aichBadFrom")).toInt(), 1);
    QCOMPARE(dbg.value(QStringLiteral("aichRecoveries")).toInt(), 0);
    QCOMPARE(total - o.data.size(), P);
}

// a trusted root, but no source said it: nobody is asked, and (r2) the recovery is given up at once, as eMule does
// (PartFile.cpp:6126), not after a wait: with both waits ten minutes long the file still ends within 20 s
void TstEngineAich::noSourceCanAnswer()
{
    OneSource o(QStringLiteral("aich-nosource"), 3 * P + 4321, 6166);
    o.cfg.corrupt = {{2 * P + 3 * B + 100, 2 * P + 3 * B + 200}};   // the last whole part (see oldBehaviourNote)
    o.cfg.aichRoot = QByteArray(20, '\x42');   // another root
    o.env.tuning.aichWaitMs = o.env.tuning.aichConnectWaitMs = 600000;
    const QString id = o.start(true);
    QVERIFY2(o.env.waitDone(id, 20000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("no source to ask", o.data.size(), total, dbg);
    QVERIFY(asked(o.ed, o.uri).isEmpty());
    QCOMPARE(total - o.data.size(), P);
}

// the last part is short (two blocks and 5 000 bytes): its short last block alone again
void TstEngineAich::lastShortPart()
{
    OneSource o(QStringLiteral("aich-last"), 2 * P + 2 * B + 5000, 6167);
    o.cfg.corrupt = {{2 * P + 2 * B + 4000, 2 * P + 2 * B + 4001}};
    const QString id = o.start(true);
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("last short part", o.data.size(), total, dbg);
    QCOMPARE(asked(o.ed, o.uri), QList<qint64>{2});
    QCOMPARE(dbg.value(QStringLiteral("aichRefetchBytes")).toLongLong(), qint64(5000));
    QCOMPARE(total - o.data.size(), qint64(5000));
}

// a file of one part: the root is the tree of its blocks; one block again
void TstEngineAich::singlePartFile()
{
    OneSource o(QStringLiteral("aich-single"), 30 * B + 777, 6168);
    o.cfg.corrupt = {{2 * B + 9, 2 * B + 10}};
    const QString id = o.start(true);
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("single part", o.data.size(), total, dbg);
    QCOMPARE(asked(o.ed, o.uri), QList<qint64>{0});
    QCOMPARE(total - o.data.size(), B);
}

// the bad block came from an HTTP source: judged by the AICH tree as any byte; only the eD2k source is asked. The black
// box proves the HTTP source sent one bad block of the about 26 it sent in the part: below eMule's 32%, it keeps its
// strike and is not banned; the eD2k source is not blamed
void TstEngineAich::otherNetworkSentTheBadBlock()
{
    Env env(QStringLiteral("aich-othernet"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    auto *http = env.addPlugin(Net::Http, NetworkPlugin::CanFetchRanges);
    const QByteArray data = randomBytes(3 * P + 4321, 6169);
    const AichTree t = aichOf(data);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig e, w;
    e.data = w.data = data;
    e.pref = w.pref = 1 << 20;
    e.bytesPerSec = 16 << 20;
    w.bytesPerSec = 32 << 20;
    // the web source takes the first half of part 1 first: [aich-616] macfix the eD2k source holds it only once the web
    // source sent it (before: it was queued for 1.2 s, which a slow machine may not beat)
    e.avail = {{0, P}, {P + P / 2, qint64(data.size())}};
    e.aichRoot = t.root;
    const qint64 sz = data.size();
    e.aichAnswer = [sz, t](qint64 part) { return entriesOf(sz, part, t); };
    w.avail = {{P, P + P / 2}};
    w.corrupt = {{P + 5 * B + 1, P + 5 * B + 2}};
    w.corruptOnce = true;
    const SearchSource se = ed->addSource(QStringLiteral("ed2k://emule"), e, QStringLiteral("emule"));
    const SearchSource sw = http->addSource(QStringLiteral("http://web/f"), w);
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = t.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 9.bin"), data.size(), h, {se, sw}));
    QTRY_VERIFY_WITH_TIMEOUT(http->served(QStringLiteral("http://web/f")) >= P / 2, 60000);
    changeSource(ed, QStringLiteral("ed2k://emule"), [](SourceConfig &c) { c.avail.clear(); }, true);
    QVERIFY2(env.waitDone(id, 60000), qPrintable(env.info(id).statusText));
    QCOMPARE(readFile(env.info(id).savePath), data);
    const QVariantMap dbg = env.engine->debugInfo(id);
    const qint64 total = served(ed) + served(http);
    report("bad block from another network", data.size(), total, dbg);
    QCOMPARE(asked(ed, QStringLiteral("ed2k://emule")), QList<qint64>{1});
    QCOMPARE(dbg.value(QStringLiteral("aichRefetchBytes")).toLongLong(), B);
    QCOMPARE(total - data.size(), B);
    QTest::qWait(300);
    const QVariantMap after = env.engine->debugInfo(id);
    QVERIFY(!srcInfo(after, QStringLiteral("web")).banned);
    QCOMPARE(srcInfo(after, QStringLiteral("web")).strikes, 1);
    QVERIFY(!srcInfo(after, QStringLiteral("emule")).banned);
    QCOMPARE(srcInfo(after, QStringLiteral("emule")).strikes, 0);
}

// the trusted root is wrong (an ed2k link whose h= is the root of a copy that differs in one block, the block this
// source sends): its recovery data is proven by that root and every block matches it, while the MD4 part hash says the
// part is bad. Nothing is kept on the root's word: the whole part again, AICH off for the download, the file right
void TstEngineAich::wrongRootNeverKeepsWrongBytes()
{
    Env env(QStringLiteral("aich-wrongroot"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 6170);
    QByteArray other = data;
    for (qint64 k = P + 4 * B; k < P + 4 * B + 50; ++k) other[int(k)] = char(other.at(int(k)) ^ 0x77);
    const AichTree wrong = aichOf(other);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig m, g;
    m.data = other;   // the copy of the root's maker
    g.data = data;
    m.pref = g.pref = 1 << 20;
    m.bytesPerSec = g.bytesPerSec = 32 << 20;
    m.aichRoot = wrong.root;
    const qint64 sz = data.size();
    m.aichAnswer = [sz, wrong](qint64 part) { return entriesOf(sz, part, wrong); };
    g.queuedMs = 2500;
    const SearchSource sm = ed->addSource(QStringLiteral("ed2k://maker"), m, QStringLiteral("maker"));
    const SearchSource sg = ed->addSource(QStringLiteral("ed2k://good"), g, QStringLiteral("good"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = wrong.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 10.bin"), data.size(), h, {sm, sg}));
    // every part verifies by its MD4 hash; the whole-file check against the (wrong) root then stops the download, as
    // before 6.16: the part file holds the right bytes, nothing of the root's copy
    QTRY_VERIFY_WITH_TIMEOUT(env.engine->debugInfo(id).value(QStringLiteral("verified")).toLongLong() == data.size(), 90000);
    QTRY_VERIFY_WITH_TIMEOUT(env.info(id).statusText.contains(QStringLiteral("Mismatch")), 30000);
    const QVariantMap dbg = env.engine->debugInfo(id);
    report("wrong trusted root", data.size(), served(ed), dbg);
    QVERIFY(dbg.value(QStringLiteral("aichOff")).toBool());
    QCOMPARE(dbg.value(QStringLiteral("aichKeptBytes")).toLongLong(), qint64(0));
    QCOMPARE(dbg.value(QStringLiteral("aichRecoveries")).toInt(), 0);
    env.engineDown(true);
    const QString part = dbg.value(QStringLiteral("partPath")).toString();
    QVERIFY(!part.isEmpty());
    QCOMPARE(readFile(part).left(int(data.size())), data);
}

// the program stops while the asked source has not answered: the part waits for recovery data across the restart, is
// asked again, and its blocks are kept
void TstEngineAich::restartWhileWaiting()
{
    OneSource o(QStringLiteral("aich-restart1"), 3 * P + 4321, 6171);
    o.cfg.corrupt = {{P + 3 * B + 100, P + 3 * B + 200}};
    o.cfg.aichSilent = true;
    o.env.tuning.aichAnswerMs = 600000;
    const QString id = o.start(true);
    QTRY_VERIFY_WITH_TIMEOUT(!asked(o.ed, o.uri).isEmpty(), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(o.env.engine->debugInfo(id).value(QStringLiteral("verified")).toLongLong() == o.data.size() - P, 30000);
    QCOMPARE(o.env.engine->debugInfo(id).value(QStringLiteral("aichRecovering")).toInt(), 1);
    const qint64 before = served(o.ed);
    o.env.engineDown(true);
    o.ed->configs[o.uri].aichSilent = false;
    o.ed->configs[o.uri].corruptOnce = false;
    o.ed->configs[o.uri].corrupt.clear();
    o.env.tuning.aichAnswerMs = 3000;
    o.env.engineUp();
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("restart while waiting for the answer", o.data.size(), total, dbg);
    QCOMPARE(before, o.data.size());
    QCOMPARE(dbg.value(QStringLiteral("aichRecoveries")).toInt(), 1);
    QCOMPARE(total - o.data.size(), B);
}

// the download is paused while the asked source has not answered: the part stays frozen (the store is kept), the
// source closed by the pause may be asked again after the resume, and the blocks are kept
void TstEngineAich::pauseWhileWaiting()
{
    OneSource o(QStringLiteral("aich-pause"), 3 * P + 4321, 6176);
    o.cfg.corrupt = {{P + 3 * B + 100, P + 3 * B + 200}};
    o.cfg.aichSilent = true;
    o.env.tuning.aichAnswerMs = 600000;
    const QString id = o.start(true);
    QTRY_VERIFY_WITH_TIMEOUT(!asked(o.ed, o.uri).isEmpty(), 30000);
    QTRY_VERIFY_WITH_TIMEOUT(o.env.engine->debugInfo(id).value(QStringLiteral("verified")).toLongLong() == o.data.size() - P, 30000);
    o.env.engine->pause(id);
    QTest::qWait(2500);   // a few ticks while paused: the recovery waits, nothing is fetched
    QVariantMap dbg = o.env.engine->debugInfo(id);
    QCOMPARE(dbg.value(QStringLiteral("aichRecovering")).toInt(), 1);
    QCOMPARE(dbg.value(QStringLiteral("held")).toLongLong(), o.data.size() - P);
    o.ed->configs[o.uri].aichSilent = false;
    o.ed->configs[o.uri].corrupt.clear();
    o.env.engine->resume(id);
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("pause while waiting for the answer", o.data.size(), total, dbg);
    QCOMPARE(dbg.value(QStringLiteral("aichRecoveries")).toInt(), 1);
    QCOMPARE(total - o.data.size(), B);
}

// the program stops after the recovery kept the part's good blocks, before the bad one came again: the kept blocks are
// in the record, only the bad block is fetched after the restart
void TstEngineAich::restartAfterRecovery()
{
    OneSource o(QStringLiteral("aich-restart2"), 3 * P + 4321, 6172);
    o.cfg.corrupt = {{2 * P + 3 * B + 100, 2 * P + 3 * B + 200}};   // the last whole part: the file is sent once before
    o.cfg.stallAfterBytes = true;   // it sends the file once, then nothing
    o.cfg.stallAt = o.data.size();
    const QString id = o.start(true);
    QTRY_VERIFY_WITH_TIMEOUT(o.env.engine->debugInfo(id).value(QStringLiteral("aichRecoveries")).toInt() == 1, 30000);
    QTRY_VERIFY_WITH_TIMEOUT(o.env.engine->debugInfo(id).value(QStringLiteral("held")).toLongLong() == o.data.size() - B, 10000);
    QTest::qWait(1500);   // the kept blocks are synced and the record stored
    o.env.engineDown(true);
    o.ed->configs[o.uri].stallAfterBytes = false;
    o.ed->configs[o.uri].corrupt.clear();   // a new TestSource would send the range wrong once more
    const qint64 before = served(o.ed);
    o.env.engineUp();
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("restart after the recovery", o.data.size(), total, dbg);
    QCOMPARE(before, o.data.size());
    QCOMPARE(total - before, B);
}

// a file above 4 GiB (generated: zeros, and random bytes in part 450 at 4.38 GB); the source has only that part. One bad
// block in it: that block again, the part verifies
void TstEngineAich::above4GiB()
{
    Env env(QStringLiteral("aich-large"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const qint64 size = 460 * P + 12345, T = 450;
    QVERIFY(T * P > (qint64(1) << 32));
    const QByteArray partT = randomBytes(P, 6173);
    // part hashes: MD4 and AICH of a zero part once, part T, the short last part
    const QByteArray zeroPart(int(P), '\0');
    const QByteArray md4Zero = hash::Md4::hash(zeroPart), md4T = hash::Md4::hash(partT), md4Last = hash::Md4::hash(QByteArray(12345, '\0'));
    QList<QByteArray> md4s;
    for (qint64 p = 0; p < 461; ++p) md4s << (p == T ? md4T : p == 460 ? md4Last : md4Zero);
    auto blocksOf = [](const QByteArray &d) {
        AichHasher a;
        a.update(d);
        a.finish();
        return a.blockHashes();
    };
    const QList<QByteArray> zeroBlocks = blocksOf(zeroPart), tBlocks = blocksOf(partT), lastBlocks = blocksOf(QByteArray(12345, '\0'));
    QList<QList<QByteArray>> perPart;
    for (qint64 p = 0; p < 461; ++p) perPart << (p == T ? tBlocks : p == 460 ? lastBlocks : zeroBlocks);
    AichTree tree;
    tree.root = AichHasher::rootFromBlocks(perPart, size, &tree.parts);
    tree.blocks = perPart;
    QCOMPARE(tree.parts.size(), 461);
    ed->hashSetOnFind << qMakePair(P, md4s);
    SourceConfig c;
    c.genSize = size;
    c.gen = [partT](qint64 off, qint64 len) {
        QByteArray out(int(len), '\0');
        for (qint64 k = 0; k < len; ++k) {
            const qint64 at = off + k;
            if (at >= T * P && at < (T + 1) * P) out[int(k)] = partT.at(int(at - T * P));
        }
        return out;
    };
    c.avail = {{T * P, (T + 1) * P}};
    c.pref = 1 << 20;
    c.corrupt = {{T * P + 30 * B + 7, T * P + 30 * B + 8}};
    c.corruptOnce = true;
    c.aichRoot = tree.root;
    c.aichAnswer = [tree](qint64 part) { return entriesOf(size, part, tree); };
    const SearchSource s = ed->addSource(QStringLiteral("ed2k://big"), c, QStringLiteral("big"));
    env.engineUp();
    FileHashes h;
    h.ed2k = hash::Ed2kHasher::fileHashFromParts(md4s);
    h.aich = tree.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Archive Large.bin"), size, h, {s}));
    QTRY_VERIFY_WITH_TIMEOUT(env.engine->debugInfo(id).value(QStringLiteral("verified")).toLongLong() == P, 60000);
    const QVariantMap dbg = env.engine->debugInfo(id);
    report("above 4 GiB (one part of it)", P, served(ed), dbg);
    QCOMPARE(asked(ed, QStringLiteral("ed2k://big")), QList<qint64>{T});
    QCOMPARE(dbg.value(QStringLiteral("aichRefetchBytes")).toLongLong(), B);
    QCOMPARE(served(ed), P + B);
    env.engine->cancel(id, true);
}

// the store: bytes for a frozen unit are not written, it is not fetched, reclaim takes only frozen bytes
void TstEngineAich::frozenPartStore()
{
    Env env(QStringLiteral("aich-store"));
    QThreadPool pool;
    const QString path = env.root + QStringLiteral("/store.part");
    engine::PartStore st(&pool, path, 3 * B, false);
    st.open();
    const QByteArray a = randomBytes(3 * B, 6174);
    QCOMPARE(st.deliver(0, a.left(int(B))).total(), B);
    st.freeze(B, 2 * B);
    QVERIFY(!st.fetchTarget().intersects(B, 2 * B));
    QCOMPARE(st.deliver(B, a.mid(int(B), int(B))).total(), qint64(0));   // dropped
    QCOMPARE(st.deliver(B - 10, a.mid(int(B - 10), 20)).total(), qint64(0));   // held before, frozen after
    QVERIFY(st.drain(5000));
    QCoreApplication::processEvents();
    st.reclaim(engine::RangeSet(0, 3 * B));   // only the frozen B..2B
    QVERIFY(st.held().contains(B, 2 * B));
    QVERIFY(!st.held().intersects(2 * B, 3 * B));
    st.thaw(B, 2 * B);
    QVERIFY(st.frozen().isEmpty());
    QCOMPARE(st.fetchTarget().total(), B);
    st.close();
}

// [rev-aich-616] reviewer: a link whose h= is wrong (the root of a copy W that differs from the real file in block 10 of
// part 1) and a hostile source "maker" that says W and sends a copy whose block 4 of part 1 is bad (so its part 1 fails
// MD4). Its recovery data is proven by W: block 4 matches the disk (the bad bytes are KEPT as held), block 10 does not
// (the disk has the real bytes) and is fetched again, from the honest source alone (the maker sent the file once).
// The part then fails MD4 again with one contributor in an isolated unit: who is banned? The honest source sent only
// right bytes. Then: does the download end?
void TstEngineAich::revWrongRootPoisonerBansHonest()
{
    Env env(QStringLiteral("rev-aich-wrongroot2"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 6190);
    QByteArray sent = data;   // what the maker sends: block 4 of part 1 bad
    for (qint64 k = P + 4 * B; k < P + 4 * B + 50; ++k) sent[int(k)] = char(sent.at(int(k)) ^ 0x77);
    QByteArray wCopy = sent;  // the root's copy: also block 10 of part 1 differs
    for (qint64 k = P + 10 * B; k < P + 10 * B + 50; ++k) wCopy[int(k)] = char(wCopy.at(int(k)) ^ 0x33);
    const AichTree w = aichOf(wCopy);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig m, g;
    m.data = sent;
    g.data = data;
    m.pref = g.pref = 1 << 20;
    m.bytesPerSec = g.bytesPerSec = 32 << 20;
    m.stallAfterBytes = true;   // the maker sends the file once
    m.stallAt = data.size();
    m.aichRoot = w.root;
    const qint64 sz = data.size();
    m.aichAnswer = [sz, w](qint64 part) { return entriesOf(sz, part, w); };
    g.queuedMs = 2500;
    const SearchSource sm = ed->addSource(QStringLiteral("ed2k://maker"), m, QStringLiteral("maker"));
    const SearchSource sg = ed->addSource(QStringLiteral("ed2k://good"), g, QStringLiteral("good"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = w.root;   // the link's wrong h=
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 40.bin"), data.size(), h, {sm, sg}));
    QElapsedTimer t;
    t.start();
    bool goodBanned = false;
    while (t.elapsed() < 40000) {
        QTest::qWait(200);
        const QVariantMap d = env.engine->debugInfo(id);
        if (srcInfo(d, QStringLiteral("good")).banned) goodBanned = true;
        if (d.value(QStringLiteral("verified")).toLongLong() == data.size()) break;
    }
    const QVariantMap dbg = env.engine->debugInfo(id);
    report("rev wrong root + poisoner", data.size(), served(ed), dbg);
    const SrcInfo gi = srcInfo(dbg, QStringLiteral("good")), mi = srcInfo(dbg, QStringLiteral("maker"));
    qInfo("rev: good banned %d (seen %d) strikes %d; maker banned %d strikes %d; verified %lld of %lld; status %s", int(gi.banned),
          int(goodBanned), gi.strikes, int(mi.banned), mi.strikes, dbg.value(QStringLiteral("verified")).toLongLong(),
          qint64(data.size()), qPrintable(env.info(id).statusText));
    QVERIFY2(!goodBanned, "the honest source was banned for bytes the wrong root made us keep");
    QVERIFY2(dbg.value(QStringLiteral("verified")).toLongLong() == data.size(), "the download did not get every part verified");
}

// [rev-aich-616] reviewer: a poisoner that sends one bad block in every part of a 10-part file (always, not once) and
// an honest source. How many bad blocks does the poisoner get delivered before it is banned, is the honest source ever
// struck, and does the file finish right?
void TstEngineAich::revPoisonerEveryPart()
{
    Env env(QStringLiteral("rev-aich-poison"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const qint64 parts = 10;
    const QByteArray data = randomBytes(parts * P - 1000, 6191);
    const AichTree t = aichOf(data);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig bad, good;
    bad.data = good.data = data;
    bad.pref = good.pref = 1 << 20;
    bad.bytesPerSec = 24 << 20;
    good.bytesPerSec = 24 << 20;
    for (qint64 p = 0; p < parts; ++p) bad.corrupt << qMakePair(p * P + 7 * B + 3, p * P + 7 * B + 4);
    bad.aichRoot = good.aichRoot = t.root;
    const qint64 sz = data.size();
    bad.aichAnswer = good.aichAnswer = [sz, t](qint64 part) { return entriesOf(sz, part, t); };
    const SearchSource sb = ed->addSource(QStringLiteral("ed2k://poison"), bad, QStringLiteral("poison"));
    const SearchSource sg = ed->addSource(QStringLiteral("ed2k://honest"), good, QStringLiteral("honest"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = t.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 41.bin"), data.size(), h, {sb, sg}));
    const bool done = env.waitDone(id, 120000);
    const QVariantMap dbg = env.engine->debugInfo(id);
    report("rev poisoner in every part", data.size(), served(ed), dbg);
    const SrcInfo pi = srcInfo(dbg, QStringLiteral("poison")), hi = srcInfo(dbg, QStringLiteral("honest"));
    qInfo("rev: done %d; poisoner banned %d strikes %d; honest banned %d strikes %d; unit failures %d", int(done), int(pi.banned),
          pi.strikes, int(hi.banned), hi.strikes, dbg.value(QStringLiteral("unitFailures")).toInt());
    QVERIFY(done);
    QCOMPARE(readFile(env.info(id).savePath), data);
    QVERIFY(!hi.banned);
}

// [rev-aich-616] reviewer: the program is killed (no shutdown: only what was stored survives) at several moments inside
// a recovery: while the answer is on its way, right when it came (the reclaim, before its sync), and shortly after.
// Parts 0, 1 and 3 come first from "bulk" (stored by then); part 2 comes 4 s later from "late", once wrong in one block.
// After the restart the file must finish with the right bytes, and what is fetched again is at most part 2
void TstEngineAich::revKillInsideRecovery()
{
    for (const int killAfterMs : {0, 150, 290, 310, 360, 700, 1500}) {
        Env env(QStringLiteral("rev-aich-kill-%1").arg(killAfterMs));
        tune(env);
        auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
        const QByteArray data = randomBytes(3 * P + 4321, 6192 + killAfterMs);
        const AichTree t = aichOf(data);
        ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
        SourceConfig bulk, late;
        bulk.data = late.data = data;
        bulk.pref = late.pref = 1 << 20;
        bulk.bytesPerSec = late.bytesPerSec = 32 << 20;
        bulk.avail = {{0, 2 * P}, {3 * P, data.size()}};
        late.avail = {{2 * P, 3 * P}};
        late.queuedMs = 4000;
        late.corrupt = {{2 * P + 3 * B + 100, 2 * P + 3 * B + 200}};
        late.corruptOnce = true;
        late.aichDelayMs = 300;
        late.aichRoot = t.root;
        const qint64 sz = data.size();
        late.aichAnswer = [sz, t](qint64 part) { return entriesOf(sz, part, t); };
        const SearchSource sb = ed->addSource(QStringLiteral("ed2k://bulk"), bulk, QStringLiteral("bulk"));
        const SearchSource sl = ed->addSource(QStringLiteral("ed2k://late"), late, QStringLiteral("late"));
        env.engineUp();
        FileHashes h = hashesOf(data, 2);
        h.aich = t.root;
        const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 42.bin"), data.size(), h, {sb, sl}));
        QTRY_VERIFY_WITH_TIMEOUT(!asked(ed, QStringLiteral("ed2k://late")).isEmpty(), 30000);
        QTest::qWait(killAfterMs);
        const QVariantMap atKill = env.engine->debugInfo(id);
        env.engineDown(false);   // killed
        ed->configs[QStringLiteral("ed2k://late")].corrupt.clear();
        ed->configs[QStringLiteral("ed2k://late")].queuedMs = 0;
        const qint64 before = served(ed);
        env.engineUp();
        const bool done = env.waitDone(id, 60000);
        const qint64 again = served(ed) - before;
        qInfo("rev kill %d ms after the ask: recoveries at the kill %d, held %lld; after the restart %lld bytes fetched, done %d",
              killAfterMs, atKill.value(QStringLiteral("aichRecoveries")).toInt(), atKill.value(QStringLiteral("held")).toLongLong(), again,
              int(done));
        QVERIFY2(done, qPrintable(env.info(id).statusText));
        QCOMPARE(readFile(env.info(id).savePath), data);
        QVERIFY(again <= P);
        env.engineDown(true);
    }
}

// [rev-aich-616] reviewer: the only source sends one block of part 1 wrong every time (the root is right). It must be
// banned, and the bytes it costs are bounded
void TstEngineAich::revOnlySourceAlwaysBad()
{
    OneSource o(QStringLiteral("rev-aich-always"), 3 * P + 4321, 6193);
    o.cfg.corrupt = {{P + 3 * B + 100, P + 3 * B + 200}};
    o.cfg.corruptOnce = false;
    const QString id = o.start(true);
    QTRY_VERIFY_WITH_TIMEOUT(srcInfo(o.env.engine->debugInfo(id), QStringLiteral("alice")).banned, 60000);
    QTest::qWait(500);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    report("rev only source always bad", o.data.size(), served(o.ed), dbg);
    QVERIFY(served(o.ed) - o.data.size() <= 3 * P);
}

// [aich-616] r2 the reviewer's case (a link's wrong root W, a source "maker" that says W and sends one bad block of part
// 1; W differs from the file in another block of part 1): the recovery keeps maker's bad block on W's word and the
// block where W is wrong is fetched again; the part fails MD4 again. That failure blames
// nobody (the kept bytes have no sender), AICH is off for the download, the next attempt is the whole part with no kept
// byte, and the file ends right by MD4 alone. Downloaded again: the block, then the whole part. [aich-616] r3 when the
// maker fetched block 10 again itself, every byte of the part came from it: it is banned (rightly: the part hash says
// it sent a wrong byte), the part is recovered again from the proven hashes, block 10 comes from the honest source and
// the part fails again: another source than the first fetched block 10, so the root is in question: AICH off as above.
// Downloaded again then: block 10 twice and the whole part
void TstEngineAich::keptBlocksFailAgain()
{
    Env env(QStringLiteral("aich-keptfail"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 6194);
    QByteArray sent = data;
    for (qint64 k = P + 4 * B; k < P + 4 * B + 50; ++k) sent[int(k)] = char(sent.at(int(k)) ^ 0x77);
    QByteArray wCopy = sent;
    for (qint64 k = P + 10 * B; k < P + 10 * B + 50; ++k) wCopy[int(k)] = char(wCopy.at(int(k)) ^ 0x33);
    const AichTree w = aichOf(wCopy);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig m, g;
    m.data = sent;
    g.data = data;
    m.pref = g.pref = 1 << 20;
    m.bytesPerSec = g.bytesPerSec = 32 << 20;
    m.stallAfterBytes = true;
    m.stallAt = data.size();
    m.aichRoot = w.root;
    const qint64 sz = data.size();
    m.aichAnswer = [sz, w](qint64 part) { return entriesOf(sz, part, w); };
    // queued until both failures are over: the maker sends block 10 again too, is the only sender of the second failure
    // (not blamed), takes the isolated part and stalls (its bytes are spent); its requests time out, it gives the part
    // up (checkTimeouts), and the honest source fetches it. Before r2 the stalled owner held the part for ever
    g.queuedMs = 4000;
    const SearchSource sm = ed->addSource(QStringLiteral("ed2k://maker"), m, QStringLiteral("maker"));
    const SearchSource sg = ed->addSource(QStringLiteral("ed2k://good"), g, QStringLiteral("good"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = w.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 43.bin"), data.size(), h, {sm, sg}));
    QTRY_VERIFY_WITH_TIMEOUT(env.engine->debugInfo(id).value(QStringLiteral("verified")).toLongLong() == data.size(), 60000);
    const QVariantMap dbg = env.engine->debugInfo(id);
    const qint64 total = served(ed);
    report("kept blocks fail again (wrong root)", data.size(), total, dbg);
    const SrcInfo gi = srcInfo(dbg, QStringLiteral("good")), mi = srcInfo(dbg, QStringLiteral("maker"));
    const int rounds = mi.banned ? 2 : 1;   // r3: the maker banned as the only sender of the part, then one more round
    // [aich-616] r4 which of the two accepted paths ran
    qInfo("kept blocks fail again: path %s; maker banned %d, recoveries %d",
          mi.banned ? "2 (maker fetched block 10 again itself: OneSender, maker banned, recovered again, then off)"
                    : "1 (block 10 fetched again by the honest source: off at once)",
          int(mi.banned), dbg.value(QStringLiteral("aichRecoveries")).toInt());
    QCOMPARE(dbg.value(QStringLiteral("aichRecoveries")).toInt(), rounds);
    QCOMPARE(dbg.value(QStringLiteral("aichKeptBytes")).toLongLong(), rounds * (P - B));
    QVERIFY(dbg.value(QStringLiteral("aichOff")).toBool());
    QVERIFY(!gi.banned);
    QCOMPARE(gi.strikes, 0);
    QCOMPARE(asked(ed, QStringLiteral("ed2k://maker")), QList<qint64>{1});   // the second round uses the proven hashes
    QCOMPARE(total - data.size(), rounds * B + P);
    env.engineDown(true);
    QCOMPARE(readFile(dbg.value(QStringLiteral("partPath")).toString()).left(int(data.size())), data);
}

// [aich-616] r2 what the download learnt about AICH (the sources whose recovery data did not prove the root, "aichBad"
// in the saved state) holds for the root it was learnt under: stored under another root it is dropped, so the source
// is asked again; stored under this root it stays (nobody else said the root: given up at once, the whole part)
void TstEngineAich::staleAichState()
{
    for (const bool sameRoot : {false, true}) {
        OneSource o(QStringLiteral("aich-stale-%1").arg(int(sameRoot)), 3 * P + 4321, 6195);
        o.cfg.corrupt = {{2 * P + 3 * B + 100, 2 * P + 3 * B + 200}};   // the last whole part (see oldBehaviourNote)
        o.cfg.queuedMs = 600000;   // nothing before the restart
        const QString id = o.start(true);
        QString key;
        QTRY_VERIFY_WITH_TIMEOUT(!(key = [&] {
            for (const QVariant &v : o.env.engine->debugInfo(id).value(QStringLiteral("sources")).toList())
                if (v.toMap().value(QStringLiteral("key")).toString().contains(QLatin1String("alice"))) return v.toMap().value(QStringLiteral("key")).toString();
            return QString();
        }()).isEmpty(), 10000);
        o.env.engineDown(true);
        QSqlQuery q = o.env.db->exec(QStringLiteral("SELECT engine_state FROM downloads WHERE id=?"), {id});
        QVERIFY(q.next());
        QVariantMap st = QCborValue::fromCbor(q.value(0).toByteArray()).toVariant().toMap();
        st.insert(QStringLiteral("aichBad"), QVariantList{key});
        st.insert(QStringLiteral("aichRoot"), QString::fromLatin1((sameRoot ? o.tree.root : QByteArray(20, '\x11')).toHex()));
        bool ok = false;
        o.env.db->exec(QStringLiteral("UPDATE downloads SET engine_state=? WHERE id=?"), {QCborValue::fromVariant(st).toCbor(), id}, &ok);
        QVERIFY(ok);
        o.ed->configs[o.uri].queuedMs = 0;
        o.env.engineUp();
        QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
        QCOMPARE(readFile(o.env.info(id).savePath), o.data);
        const QVariantMap dbg = o.env.engine->debugInfo(id);
        const qint64 total = served(o.ed);
        report(sameRoot ? "aichBad stored under this root" : "aichBad stored under another root", o.data.size(), total, dbg);
        QCOMPARE(dbg.value(QStringLiteral("aichBadFrom")).toInt(), sameRoot ? 1 : 0);
        QCOMPARE(asked(o.ed, o.uri), sameRoot ? QList<qint64>{} : QList<qint64>{2});
        QCOMPARE(total - o.data.size(), sameRoot ? P : B);
        o.env.engineDown(true);
    }
}

// [rev-aich-616] r2 reviewer: an isolated unit's owner stops sending, its request times out (it gives the unit up,
// r2 checkTimeouts), and its bytes then come late anyway (a slow link, the cancel not honoured). A third source may take
// the unit meanwhile. The file must end right, the late bytes must not be taken from a request that was cancelled, and
// nobody honest is banned. "first" sends part 1 wrong once (no AICH root: the whole part again)
void TstEngineAich::revR2OwnerTimesOutDeliversLate()
{
    Env env(QStringLiteral("rev2-aich-late"));
    tune(env);
    env.tuning.requestTimeoutMs = 2000;
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 6194);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig a, b, c;
    a.data = b.data = c.data = data;
    a.pref = b.pref = c.pref = 1 << 20;
    a.bytesPerSec = 32 << 20;
    b.bytesPerSec = c.bytesPerSec = 8 << 20;
    a.corrupt = {{P + 5 * B, P + 5 * B + 10}};
    a.corruptOnce = true;
    a.stallAfterBytes = true;   // it sends the file once, then nothing (its open request times out too)
    a.stallAt = data.size();
    b.queuedMs = 1500;   // after "first" sent the file
    c.queuedMs = 1500;   // ready too: it may take the unit the owner gives up
    c.maxPending = 1;
    b.pauseAt = 1 << 20;   // one MiB into what it sends (part 1, the isolated unit)
    b.pauseMs = 5000;      // its requests time out after 2 s; its bytes come 3 s after that
    b.ignoreCancel = true;
    const SearchSource sa = ed->addSource(QStringLiteral("ed2k://first"), a, QStringLiteral("first"));
    const SearchSource sb = ed->addSource(QStringLiteral("ed2k://owner"), b, QStringLiteral("owner"));
    const SearchSource sc = ed->addSource(QStringLiteral("ed2k://third"), c, QStringLiteral("third"));
    env.engineUp();
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 43.bin"), data.size(), hashesOf(data, 2), {sa, sb, sc}));
    const bool done = env.waitDone(id, 60000);
    QTest::qWait(500);
    const QVariantMap dbg = env.engine->debugInfo(id);
    auto srv = [&](const QString &u) { qint64 n = 0; for (const auto &st : ed->stats) if (st->uri == u) n += st->served; return n; };
    const SrcInfo ai = srcInfo(dbg, QStringLiteral("first")), bi = srcInfo(dbg, QStringLiteral("owner")), ci = srcInfo(dbg, QStringLiteral("third"));
    qInfo("rev r2 late: done %d; served first %lld owner %lld third %lld; banned first %d owner %d third %d; strikes owner %d third %d; "
          "unit failures %d", int(done), srv(QStringLiteral("ed2k://first")), srv(QStringLiteral("ed2k://owner")), srv(QStringLiteral("ed2k://third")),
          int(ai.banned), int(bi.banned), int(ci.banned), bi.strikes, ci.strikes, dbg.value(QStringLiteral("unitFailures")).toInt());
    QVERIFY2(done, qPrintable(env.info(id).statusText));
    QCOMPARE(readFile(env.info(id).savePath), data);
    QVERIFY(!bi.banned);
    QVERIFY(!ci.banned);
    QCOMPARE(dbg.value(QStringLiteral("unitFailures")).toInt(), 1);
}

// [rev-aich-616] r2 reviewer: the root is RIGHT. A poisoner sends block 7 of part 0 wrong every time it sends it, an
// honest source sends the rest; the recovery keeps 52 blocks and the poisoner gets the re-fetch of block 7 (the honest
// source starts late), so the part fails again after kept blocks. Is recovery then off for the download (an honest
// root switched off by one block), is the poisoner judged, and what does the next bad part cost?
void TstEngineAich::revR2PoisonerRepoisonsRefetch()
{
    Env env(QStringLiteral("rev2-aich-repoison"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 6195);
    const AichTree t = aichOf(data);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig bad, good;
    bad.data = good.data = data;
    bad.pref = good.pref = 1 << 20;
    bad.bytesPerSec = 32 << 20;
    good.bytesPerSec = 32 << 20;
    bad.avail = {{0, P}};   // only part 0
    bad.corrupt = {{7 * B + 3, 7 * B + 4}};   // always
    good.corrupt = {{2 * P + 9 * B, 2 * P + 9 * B + 1}};   // an honest transfer error in part 2, once
    good.corruptOnce = true;
    good.avail = {{P, 3 * P + 4321}};   // not part 0 at first: the re-fetch of block 7 can only go to the poisoner
    good.availAllAfterMs = 8000;   // [aich-616] r3 then it has part 0 too (the file can end once the poisoner is banned)
    bad.aichRoot = good.aichRoot = t.root;
    const qint64 sz = data.size();
    bad.aichAnswer = good.aichAnswer = [sz, t](qint64 part) { return entriesOf(sz, part, t); };
    const SearchSource sb = ed->addSource(QStringLiteral("ed2k://poison"), bad, QStringLiteral("poison"));
    const SearchSource sg = ed->addSource(QStringLiteral("ed2k://honest"), good, QStringLiteral("honest"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = t.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 44.bin"), data.size(), h, {sb, sg}));
    QTRY_VERIFY_WITH_TIMEOUT(env.engine->debugInfo(id).value(QStringLiteral("unitFailures")).toInt() >= 2, 30000);
    // the poisoner is the only source of part 0: it is banned once it sends the whole part wrong again (isolated)
    QTRY_VERIFY_WITH_TIMEOUT(srcInfo(env.engine->debugInfo(id), QStringLiteral("poison")).banned, 30000);
    // [aich-616] r3 the poisoner sent every byte of part 0 in both attempts: banned by the part hash alone, AICH stays on,
    // part 0 is recovered again and block 7 comes from the honest source once it has part 0
    const bool done = env.waitDone(id, 60000);
    const QVariantMap dbg = env.engine->debugInfo(id);
    report("rev r2 poisoner re-poisons the re-fetch (right root)", data.size(), served(ed), dbg);
    const SrcInfo pi = srcInfo(dbg, QStringLiteral("poison")), hi = srcInfo(dbg, QStringLiteral("honest"));
    qInfo("rev r2 repoison: done %d; poisoner banned %d strikes %d; honest banned %d strikes %d; aichOff %d", int(done), int(pi.banned),
          pi.strikes, int(hi.banned), hi.strikes, int(dbg.value(QStringLiteral("aichOff")).toBool()));
    // red on purpose (green since [aich-616] r3): one re-poisoned block switches recovery off for the whole download
    // although the root is right. From then on 6.15's rules hold: the honest source's one-byte transfer error in part 2 costs the whole part and
    // gets it banned by the black box ("had sent 9728000 bad bytes"), and the download gives up (2 sources banned)
    QVERIFY2(!dbg.value(QStringLiteral("aichOff")).toBool(), "one re-poisoned block switched AICH recovery off for the download (the root is right)");
    QVERIFY(!hi.banned);
    QVERIFY(pi.banned);   // [aich-616] r3
    QVERIFY2(done, qPrintable(env.info(id).statusText));
    QCOMPARE(readFile(env.info(id).savePath), data);
    QVERIFY(hi.strikes <= 1);   // its strike for part 2 stays (it did send that block wrong), no ban
    QCOMPARE(served(ed) - data.size(), 3 * B);   // block 7 twice, block 9 of part 2 once
}

// [aich-616] r3 the mixed case under a wrong root W (built from what "x" sends, and wrong in blocks 3 and 20 of part 1):
// x alone has blocks 0 to 9 of part 1 and sends block 4 wrong once (W proves that wrong block), y sends 3 MiB (from
// block 10 of part 1: block 20 among them) and then nothing, z comes later and has all but x's blocks. The recovery
// keeps block 4 and finds blocks 3 and 20 bad; x fetches block 3 again (it sent it the first time), z fetches block 20
// (y had sent it). The part fails again: a block came again from another source than the first: the root is in
// question, nobody is blamed, AICH off at this first failure after kept blocks (one recovery only: [aich-616] r4 with
// the first-sender check gone it would be recovered again), the whole part by MD4 alone, and the file ends right
void TstEngineAich::keptFailMixedSenders()
{
    Env env(QStringLiteral("aich-mixed"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 6196);
    const qint64 sz = data.size();
    QByteArray wCopy = data;
    for (qint64 k = P + 4 * B + 7; k < P + 4 * B + 57; ++k) wCopy[int(k)] = char(wCopy.at(int(k)) ^ 0x5a);   // as x sends it
    for (qint64 k = P + 3 * B; k < P + 3 * B + 50; ++k) wCopy[int(k)] = char(wCopy.at(int(k)) ^ 0x33);
    for (qint64 k = P + 20 * B; k < P + 20 * B + 50; ++k) wCopy[int(k)] = char(wCopy.at(int(k)) ^ 0x33);
    const AichTree w = aichOf(wCopy);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig x, y, z;
    x.data = y.data = z.data = data;
    x.pref = y.pref = z.pref = 1 << 20;
    x.bytesPerSec = y.bytesPerSec = z.bytesPerSec = 32 << 20;
    x.avail = {{P, P + 10 * B}};
    x.corrupt = {{P + 4 * B + 7, P + 4 * B + 57}};
    x.corruptOnce = true;
    y.avail = z.avail = {{0, P}, {P + 10 * B, sz}};
    y.stallAfterBytes = true;   // [aich-616] r4 well before its share: block 20 again can only come from z
    y.stallAt = 3 << 20;
    z.queuedMs = 2500;
    env.tuning.requestTimeoutMs = 3000;   // y's stalled requests go on to z
    x.aichRoot = y.aichRoot = z.aichRoot = w.root;
    x.aichAnswer = y.aichAnswer = z.aichAnswer = [sz, w](qint64 part) { return entriesOf(sz, part, w); };
    const SearchSource sx = ed->addSource(QStringLiteral("ed2k://x"), x, QStringLiteral("x"));
    const SearchSource sy = ed->addSource(QStringLiteral("ed2k://y"), y, QStringLiteral("y"));
    const SearchSource sz2 = ed->addSource(QStringLiteral("ed2k://z"), z, QStringLiteral("z"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = w.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 45.bin"), sz, h, {sx, sy, sz2}));
    QTRY_VERIFY_WITH_TIMEOUT(env.engine->debugInfo(id).value(QStringLiteral("verified")).toLongLong() == sz, 60000);
    const QVariantMap dbg = env.engine->debugInfo(id);
    report("kept blocks fail again, blocks from their first and from another sender (wrong root)", sz, served(ed), dbg);
    QVERIFY(dbg.value(QStringLiteral("aichOff")).toBool());
    QCOMPARE(dbg.value(QStringLiteral("aichRecoveries")).toInt(), 1);   // off at the first failure after kept blocks
    // [aich-616] r4 no failure here had a single sender: nobody may be banned (OneSender with two senders would ban one)
    for (const QString &n : {QStringLiteral("x"), QStringLiteral("y"), QStringLiteral("z")})
        QVERIFY2(!srcInfo(dbg, n).banned, qPrintable(n + QStringLiteral(" was banned")));
    QCOMPARE(dbg.value(QStringLiteral("banned")).toInt(), 0);
    env.engineDown(true);
    QCOMPARE(readFile(dbg.value(QStringLiteral("partPath")).toString()).left(int(sz)), data);
}

// [aich-616] r3 a state saved with a kept mark ("aichKept") whose kept bytes the record does not hold (saved before they
// were synced, then killed): the mark is not taken. The part's failure is then judged as any first failure (a recovery
// that fetches one block again), not as a failure after kept blocks (AICH off, nobody blamed)
void TstEngineAich::staleKeptMark()
{
    OneSource o(QStringLiteral("aich-stalekept"), 3 * P + 4321, 6197);
    o.cfg.corrupt = {{2 * P + 3 * B + 100, 2 * P + 3 * B + 200}};   // the last whole part (see oldBehaviourNote)
    o.cfg.queuedMs = 600000;   // nothing before the restart
    const QString id = o.start(true);
    QTest::qWait(500);
    o.env.engineDown(true);
    QSqlQuery q = o.env.db->exec(QStringLiteral("SELECT engine_state FROM downloads WHERE id=?"), {id});
    QVERIFY(q.next());
    QVariantMap st = QCborValue::fromCbor(q.value(0).toByteArray()).toVariant().toMap();
    st.insert(QStringLiteral("aichKept"),
              QVariantList{QVariantMap{{QStringLiteral("u"), 2 * P}, {QStringLiteral("r"), QVariantList{QVariantList{2 * P, 2 * P + 10 * B}}}}});
    bool ok = false;
    o.env.db->exec(QStringLiteral("UPDATE downloads SET engine_state=? WHERE id=?"), {QCborValue::fromVariant(st).toCbor(), id}, &ok);
    QVERIFY(ok);
    o.ed->configs[o.uri].queuedMs = 0;
    o.env.engineUp();
    QVERIFY2(o.env.waitDone(id, 60000), qPrintable(o.env.info(id).statusText));
    QCOMPARE(readFile(o.env.info(id).savePath), o.data);
    const QVariantMap dbg = o.env.engine->debugInfo(id);
    const qint64 total = served(o.ed);
    report("a kept mark the record does not hold", o.data.size(), total, dbg);
    QVERIFY(!dbg.value(QStringLiteral("aichOff")).toBool());
    QCOMPARE(dbg.value(QStringLiteral("aichRecoveries")).toInt(), 1);
    QCOMPARE(total - o.data.size(), B);
    o.env.engineDown(true);
}

// [rev-aich-616] r3 reviewer: a link's wrong root W (built from what "maker" sends: block 4 of part 1 bad; W is also
// wrong in block 10) and an honest Gnutella copy found by name ("gnut", a candidate: not trusted until a unit of it
// verifies). maker is the only sender of part 1: its failure after kept blocks (maker fetched block 10 again itself) is
// OneSender and maker is banned, rightly. The part is recovered again from W's proven hashes (maker's bad block 4 is
// kept again) and block 10 is fetched by the candidate, its first bytes in the download. The part fails MD4 again
// because of the kept block, and onUnitFailed takes the untrusted branch BEFORE the AICH one: the candidate, which sent
// only right bytes, is banned ("Did not match") and, being the last of its network, the Gnutella copy is dropped.
// An honest eD2k source "late" lets the file end
void TstEngineAich::revR3CandidateBannedThroughWrongRoot()
{
    Env env(QStringLiteral("rev3-aich-cand"));
    tune(env);
    env.tuning.requestTimeoutMs = 3000;
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    auto *gn = env.addPlugin(Net::Gnutella, NetworkPlugin::CanFetchRanges);
    const QByteArray data = randomBytes(3 * P + 4321, 6290);
    QByteArray sent = data;
    for (qint64 k = P + 4 * B; k < P + 4 * B + 50; ++k) sent[int(k)] = char(sent.at(int(k)) ^ 0x77);
    QByteArray wCopy = sent;
    for (qint64 k = P + 10 * B; k < P + 10 * B + 50; ++k) wCopy[int(k)] = char(wCopy.at(int(k)) ^ 0x33);
    const AichTree w = aichOf(wCopy);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig m, c, l;
    m.data = sent;
    c.data = l.data = data;
    m.pref = c.pref = l.pref = 1 << 20;
    m.bytesPerSec = c.bytesPerSec = l.bytesPerSec = 32 << 20;
    m.aichRoot = w.root;
    const qint64 sz = data.size();
    m.aichAnswer = [sz, w](qint64 part) { return entriesOf(sz, part, w); };
    c.queuedMs = 2500;   // after maker's two attempts at part 1
    l.queuedMs = 9000;   // after the candidate's
    const SearchSource sm = ed->addSource(QStringLiteral("ed2k://maker"), m, QStringLiteral("maker"));
    SearchSource sc = gn->addSource(QStringLiteral("gnut://9.0.0.1/ep46.bin"), c, QStringLiteral("gnut"));
    sc.extra.insert(QStringLiteral("candidate"), true);
    sc.extra.insert(QStringLiteral("hashes"), hashesOf(data, 1).toVariant());   // its SHA-1 (right; the download has none)
    const SearchSource sl = ed->addSource(QStringLiteral("ed2k://late"), l, QStringLiteral("late"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = w.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 46.bin"), sz, h, {sm, sc, sl}));
    QElapsedTimer t;
    t.start();
    bool candBanned = false;
    while (t.elapsed() < 45000) {
        QTest::qWait(100);
        const QVariantMap d = env.engine->debugInfo(id);
        if (srcInfo(d, QStringLiteral("gnut")).banned) candBanned = true;
        if (d.value(QStringLiteral("verified")).toLongLong() == sz) break;
    }
    const QVariantMap dbg = env.engine->debugInfo(id);
    report("rev r3 candidate after a wrong root's kept block", sz, served(ed) + served(gn), dbg);
    qInfo("rev r3 cand: maker banned %d; candidate banned %d (seen %d); late banned %d; verified %lld of %lld; gnut served %lld; candNets %s",
          int(srcInfo(dbg, QStringLiteral("maker")).banned), int(srcInfo(dbg, QStringLiteral("gnut")).banned), int(candBanned),
          int(srcInfo(dbg, QStringLiteral("late")).banned), dbg.value(QStringLiteral("verified")).toLongLong(), sz, served(gn),
          qPrintable(QString::fromUtf8(QCborValue::fromVariant(dbg.value(QStringLiteral("candNets"))).toDiagnosticNotation().toUtf8())));
    QVERIFY2(served(gn) > 0, "the candidate was not used: the row did not reach its case");
    QVERIFY2(!candBanned, "an honest candidate that sent only right bytes was banned for a block the wrong root made us keep");
    QVERIFY(!srcInfo(dbg, QStringLiteral("late")).banned);
}

// [rev-aich-616] r3 reviewer: one liar, and (withRoot) a RIGHT root. "liar" sends block 7 of part 0 wrong every time and
// has parts 0 and 1; "honest" sends only right bytes and has the second half of part 0 and part 1 (as a partial
// Gnutella source would, or any source whose map covers part of a unit), everything after 8 s. The first attempt at
// part 0 is written by both: a strike each. With the root: the re-fetch of block 7 is liar's (the only source with the
// whole unit): Again; the recovery avoids liar but nobody else can fetch the block, so liar fetches it again (the
// fallback) and the part fails a third time: Off, AICH is switched off for the download by one liar under a right
// root. Then (with or without the root) the unit is isolated and is to come "whole, from one source", but r3 item 2
// lets only a source with the whole unit own it and does not keep "honest" away: both write part 0 again, each
// failure strikes both, and at the third strike the honest source is banned with the liar ("giving up: 2 sources
// banned"). Before r3 whoever asked first owned the unit: the partial source (a stall, the reason for item 2) or the
// liar, alone, banned by the isolation rule at its next failure; the honest one was not struck a second time
void TstEngineAich::revR3PartialHolderStruck(bool withRoot)
{
    Env env(QStringLiteral("rev3-aich-partial-%1").arg(int(withRoot)));
    tune(env);
    env.tuning.requestTimeoutMs = 3000;
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 6291);
    const qint64 sz = data.size();
    const AichTree t = aichOf(data);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig liar, honest;
    liar.data = honest.data = data;
    liar.pref = honest.pref = 1 << 20;
    liar.bytesPerSec = 8 << 20;
    honest.bytesPerSec = 32 << 20;
    liar.avail = {{0, 2 * P}};
    liar.corrupt = {{7 * B + 3, 7 * B + 4}};   // always
    honest.avail = {{P / 2, 2 * P}};
    honest.availAllAfterMs = 8000;
    if (withRoot) {
        liar.aichRoot = honest.aichRoot = t.root;
        liar.aichAnswer = honest.aichAnswer = [sz, t](qint64 part) { return entriesOf(sz, part, t); };
    }
    const SearchSource sl = ed->addSource(QStringLiteral("ed2k://liar"), liar, QStringLiteral("liar"));
    const SearchSource sh = ed->addSource(QStringLiteral("ed2k://honest"), honest, QStringLiteral("honest"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    if (withRoot) h.aich = t.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 47.bin"), sz, h, {sl, sh}));
    QElapsedTimer clock;
    clock.start();
    bool honestBanned = false;
    qint64 offAtMs = -1;
    while (clock.elapsed() < 45000) {
        QTest::qWait(100);
        const QVariantMap d = env.engine->debugInfo(id);
        if (srcInfo(d, QStringLiteral("honest")).banned) honestBanned = true;
        if (offAtMs < 0 && d.value(QStringLiteral("aichOff")).toBool()) offAtMs = clock.elapsed();
        if (env.info(id).state == TransferState::Completed) break;
    }
    QTest::qWait(300);
    const QVariantMap dbg = env.engine->debugInfo(id);
    report(withRoot ? "rev r3 partial holder (right root)" : "rev r3 partial holder (no root)", sz, served(ed), dbg);
    qInfo("rev r3 partial %d: AICH off %d (at %lld ms); liar banned %d strikes %d; honest banned %d (seen %d) strikes %d; done %d; status %s",
          int(withRoot), int(dbg.value(QStringLiteral("aichOff")).toBool()), offAtMs, int(srcInfo(dbg, QStringLiteral("liar")).banned),
          srcInfo(dbg, QStringLiteral("liar")).strikes, int(srcInfo(dbg, QStringLiteral("honest")).banned), int(honestBanned),
          srcInfo(dbg, QStringLiteral("honest")).strikes, int(env.info(id).state == TransferState::Completed), qPrintable(env.info(id).statusText));
    // [aich-616] r4 known limit of 6.16 (M1): one liar that is the only ready source with the whole unit goes Again, then
    // fetches the block itself again (the fallback) and switches AICH off for the download. 6.17: a black box per
    // 180 KiB block for every eD2k failure, and AICH off per unit instead of per download
    if (withRoot) QEXPECT_FAIL("", "6.17: AICH off per unit, black box per block for every eD2k failure", Continue);
    if (withRoot) QVERIFY2(!dbg.value(QStringLiteral("aichOff")).toBool(), "one liar switched AICH recovery off for the download under a right root");
    QVERIFY2(!honestBanned, "an honest source that sent only right bytes was banned: the isolated re-fetch was shared with the liar");
    // [rev-aich-616] r4 reviewer: H1(a) keeps the honest partial source out of the isolated unit while the liar (whole
    // unit) is ready, so it is never in a failed re-fetch: no strike at all. Without H1(a) it gets one (and only H1(b)
    // and the strike on proof keep it from a ban): this line is the only one that kills a mutant with H1(a) removed
    QCOMPARE(srcInfo(dbg, QStringLiteral("honest")).strikes, 0);
    QVERIFY2(env.info(id).state == TransferState::Completed, qPrintable(env.info(id).statusText));
}
void TstEngineAich::revR3LiarAloneHolderSwitchesOff() { revR3PartialHolderStruck(true); }
void TstEngineAich::revR3PartialHolderNoAich() { revR3PartialHolderStruck(false); }

// [rev-aich-616] r3 reviewer: a short fuzz through the fakes. Each run: a 4-unit file, 2 to 4 sources of which 1 or 2
// are liars (1 to 3 single-byte bad blocks in random places, always or once, sometimes stalling), the others send only
// right bytes (honest) and have everything after a while; the trusted root right, or (1 in 3) W built from the first
// liar's copy and wrong in 1 or 2 more blocks. Asserted: no honest source is ever banned, a finished file / a fully
// verified part file holds the right bytes, and each run ends (every unit verified) within 60 s.
// MX_REV3_FUZZ_RUNS (default 2; the reviewer ran 12 and more), MX_REV3_FUZZ_SEED (default 1)
void TstEngineAich::revR3Fuzz()
{
    const int runs = qMax(1, qEnvironmentVariableIsSet("MX_REV3_FUZZ_RUNS") ? qEnvironmentVariableIntValue("MX_REV3_FUZZ_RUNS") : 2);   // [aich-616] r4 short by default
    const int seed0 = qEnvironmentVariableIsSet("MX_REV3_FUZZ_SEED") ? qEnvironmentVariableIntValue("MX_REV3_FUZZ_SEED") : 1;
    const bool hard = qEnvironmentVariableIntValue("MX_REV3_FUZZ_HARD") == 1;
    int honestBans = 0, wrongBytes = 0, notEnded = 0, offs = 0;
    QStringList fails;
    for (int run = 0; run < runs; ++run) {
        const int seed = seed0 + run;
        QRandomGenerator rng(quint32(seed) * 7919u + 13u);
        Env env(QStringLiteral("rev3-fuzz-%1").arg(seed));
        tune(env);
        env.tuning.requestTimeoutMs = 3000;
        auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
        const qint64 sz = 3 * P + 4321;
        const QByteArray data = randomBytes(sz, quint32(7000 + seed));
        const AichTree right = aichOf(data);
        ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
        const int nSrc = 2 + int(rng.bounded(3));
        const int nLiars = 1 + int(rng.bounded(qMin(2, nSrc - 1)));
        const bool wrongRoot = rng.bounded(3) == 0;
        auto randBlock = [&](int part) {
            const qint64 s = qint64(part) * P;
            const qint64 e = qMin(s + P, sz);
            const qint64 nb = (e - s + B - 1) / B;
            return s + qint64(rng.bounded(quint32(nb))) * B;
        };
        QList<SourceConfig> cfgs;
        for (int i = 0; i < nSrc; ++i) {
            SourceConfig c;
            c.data = data;
            c.pref = 1 << 20;
            c.bytesPerSec = int((8 + rng.bounded(25)) << 20);
            c.queuedMs = int(rng.bounded(3)) * 1000;
            if (hard) {   // MX_REV3_FUZZ_HARD=1: liars fast and first, a bad block in every part they send
                c.bytesPerSec = i < nLiars ? int((24 + rng.bounded(9)) << 20) : int((8 + rng.bounded(17)) << 20);
                c.queuedMs = i < nLiars ? 0 : int(rng.bounded(1500));
            }
            if (i < nLiars && hard)
                for (int part = 0; part < 3; ++part) {
                    const qint64 b = randBlock(part);
                    c.corrupt << qMakePair(b + 11, b + 12);
                }
            if (i < nLiars) {
                const int n = 1 + int(rng.bounded(3));
                for (int k = 0; k < n; ++k) {
                    const qint64 b = randBlock(int(rng.bounded(4)));
                    const qint64 at = b + qint64(rng.bounded(quint32(qMin(B, sz - b))));
                    c.corrupt << qMakePair(at, at + 1);
                }
                c.corruptOnce = rng.bounded(3) == 0;
                if (rng.bounded(4) == 0) {
                    c.stallAfterBytes = true;
                    c.stallAt = sz / 2 + qint64(rng.bounded(quint32(sz)));
                }
                if (rng.bounded(2) == 0) {   // a part of the file only
                    const int p0 = int(rng.bounded(3));
                    c.avail = {{qint64(p0) * P, qMin(sz, qint64(p0 + 2) * P)}};
                }
            } else {
                if (rng.bounded(2) == 0) {
                    const int p0 = int(rng.bounded(3));
                    c.avail = {{qint64(p0) * P, qMin(sz, qint64(p0 + 1) * P + P / 2)}};
                    c.availAllAfterMs = 3000 + int(rng.bounded(6000));
                }
            }
            cfgs << c;
        }
        QByteArray wCopy = data;
        for (const auto &r : std::as_const(cfgs[0].corrupt))
            for (qint64 k = r.first; k < r.second; ++k) wCopy[int(k)] = char(wCopy.at(int(k)) ^ 0x5a);
        const int extra = 1 + int(rng.bounded(2));
        for (int k = 0; k < extra; ++k) {
            const qint64 b = randBlock(int(rng.bounded(4)));
            wCopy[int(b)] = char(wCopy.at(int(b)) ^ 0x33);
        }
        const AichTree w = aichOf(wCopy);
        const AichTree &tr = wrongRoot ? w : right;
        QList<SearchSource> srcs;
        QStringList names;
        for (int i = 0; i < nSrc; ++i) {
            SourceConfig &c = cfgs[i];
            // under the wrong root the liars say it (the link's maker); honest sources say the real root
            const AichTree &said = (wrongRoot && i >= nLiars) ? right : tr;
            c.aichRoot = said.root;
            c.aichAnswer = [said](qint64 part) { return entriesOf(sz, part, said); };
            const QString n = (i < nLiars ? QStringLiteral("liar%1") : QStringLiteral("honest%1")).arg(i);
            names << n;
            srcs << ed->addSource(QStringLiteral("ed2k://") + n, c, n);
        }
        env.engineUp();
        FileHashes h = hashesOf(data, 2);
        h.aich = tr.root;
        const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode %1.bin").arg(100 + seed), sz, h, srcs));
        QElapsedTimer clock;
        clock.start();
        QSet<QString> bannedHonest;
        bool ended = false;
        while (clock.elapsed() < 60000) {
            QTest::qWait(100);
            const QVariantMap d = env.engine->debugInfo(id);
            for (int i = nLiars; i < nSrc; ++i)
                if (srcInfo(d, names[i]).banned) bannedHonest.insert(names[i]);
            if (d.value(QStringLiteral("verified")).toLongLong() == sz) { ended = true; break; }
        }
        QTest::qWait(500);   // a black box verdict after the last verification
        QVariantMap dbg = env.engine->debugInfo(id);
        if (!wrongRoot)   // (under a wrong root the whole-file check against it follows: 6.15's rules, not AICH's)
            for (int i = nLiars; i < nSrc; ++i)
                if (srcInfo(dbg, names[i]).banned) bannedHonest.insert(names[i]);
        const bool off = dbg.value(QStringLiteral("aichOff")).toBool();
        offs += off ? 1 : 0;
        bool bytesOk = true;
        if (ended) {
            if (!wrongRoot) env.waitDone(id, 10000);
            const QString path = env.info(id).state == TransferState::Completed ? env.info(id).savePath : dbg.value(QStringLiteral("partPath")).toString();
            env.engineDown(true);
            bytesOk = readFile(path).left(int(sz)) == data;
        } else {
            env.engineDown(true);
        }
        QStringList liarText;
        for (int i = 0; i < nLiars; ++i) {
            QStringList r;
            for (const auto &x : std::as_const(cfgs[i].corrupt)) r << QString::number(x.first / P) + QLatin1Char(':') + QString::number((x.first % P) / B);
            liarText << QStringLiteral("%1[%2%3%4%5]").arg(names[i], r.join(QLatin1Char(',')), cfgs[i].corruptOnce ? QStringLiteral(" once") : QString(),
                                                         cfgs[i].stallAfterBytes ? QStringLiteral(" stall") : QString(),
                                                         cfgs[i].avail.isEmpty() ? QString() : QStringLiteral(" partial"));
        }
        const QString line = QStringLiteral("fuzz seed %1: %2 sources, %3 root, liars %4; ended %5 in %6 ms, AICH off %7, unit failures %8, "
                                            "recoveries %9, honest banned {%10}, bytes ok %11")
                                 .arg(seed).arg(nSrc).arg(wrongRoot ? QStringLiteral("WRONG") : QStringLiteral("right"), liarText.join(QLatin1Char(' ')))
                                 .arg(int(ended)).arg(clock.elapsed()).arg(int(off)).arg(dbg.value(QStringLiteral("unitFailures")).toInt())
                                 .arg(dbg.value(QStringLiteral("aichRecoveries")).toInt()).arg(QStringList(bannedHonest.values()).join(QLatin1Char(',')))
                                 .arg(int(bytesOk));
        qInfo("%s", qPrintable(line));
        if (!bannedHonest.isEmpty()) { ++honestBans; fails << line; }
        if (!bytesOk) { ++wrongBytes; fails << line; }
        if (!ended) { ++notEnded; fails << line; }
    }
    qInfo("fuzz: %d runs, honest banned in %d, wrong bytes in %d, not ended in %d, AICH off in %d", runs, honestBans, wrongBytes, notEnded, offs);
    QVERIFY2(wrongBytes == 0, qPrintable(fails.join(QLatin1Char('\n'))));
    QVERIFY2(honestBans == 0, qPrintable(fails.join(QLatin1Char('\n'))));
    QVERIFY2(notEnded == 0, qPrintable(fails.join(QLatin1Char('\n'))));
}

namespace {
// [aich-616] macfix the strike race by construction, not by speed: the poisoner alone holds block 7 of every part (and
// sends it wrong, then nothing more), the honest source first holds block 0 only. The test lets the honest source hold
// more (as a partial source's map grows) only once it has seen what it waits for: first every block 7 sent, then (all
// but block 7) every part failed, then (everything) the parts can verify. No part can verify before the last step,
// whatever source the scheduler picks and however slow the machine
struct StrikeRace {
    static constexpr qint64 parts = 6;
    QByteArray data;
    QString poison = QStringLiteral("ed2k://poison"), honest = QStringLiteral("ed2k://honest");
    QList<QPair<qint64, qint64>> sevens, others;
    StrikeRace() : data(randomBytes(parts * P - 1000, 6198))
    {
        qint64 at = 0;
        for (qint64 p = 0; p < parts; ++p) {
            sevens << qMakePair(p * P + 7 * B, p * P + 8 * B);
            others << qMakePair(at, p * P + 7 * B);
            at = p * P + 8 * B;
        }
        others << qMakePair(at, qint64(data.size()));
    }
    QList<SearchSource> add(TestPlugin *ed, const QByteArray &root, const AichTree &t) const
    {
        SourceConfig bad, good;
        bad.data = good.data = data;
        bad.pref = good.pref = 1 << 20;
        bad.bytesPerSec = good.bytesPerSec = 32 << 20;
        bad.avail = sevens;
        for (qint64 p = 0; p < parts; ++p) bad.corrupt << qMakePair(p * P + 7 * B + 3, p * P + 7 * B + 4);
        bad.stallAfterBytes = true;   // its blocks once, then nothing: a block 7 again never comes from it
        bad.stallAt = parts * B;
        good.avail = {{0, B}};
        if (!root.isEmpty()) {
            bad.aichRoot = good.aichRoot = root;
            const qint64 sz = data.size();
            bad.aichAnswer = good.aichAnswer = [sz, t](qint64 part) { return entriesOf(sz, part, t); };
        }
        return {ed->addSource(poison, bad, QStringLiteral("poison")), ed->addSource(honest, good, QStringLiteral("honest"))};
    }
    // the honest source holds `avail` from now on (empty: everything)
    void grant(TestPlugin *ed, const QList<QPair<qint64, qint64>> &avail) const
    {
        changeSource(ed, honest, [&avail](SourceConfig &c) { c.avail = avail; }, true);
    }
};
} // namespace

// [aich-616] r3b the strike race, forced: a poisoner sends one bad block in every part, an honest source the rest, and
// every part fails before any can verify. On d7e6bae the honest source had a strike for every failed part the black
// box would forgive, and was banned at its third.
// [aich-616] r4 now a failure the black box records strikes nobody; the box strikes or bans who sent a wrong byte once
// the part verifies: the honest source is never struck, the poisoner is banned and the file ends right.
// [aich-616] macfix all six parts fail before any verifies by construction (StrikeRace), not by late answers
void TstEngineAich::strikeRaceHonestNotBanned()
{
    Env env(QStringLiteral("aich-race"));
    tune(env);
    env.tuning.requestTimeoutMs = 3000;   // a block 7 asked of the poisoner (which sends nothing more) goes to the honest source
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const StrikeRace r;
    const AichTree t = aichOf(r.data);
    const qint64 sz = r.data.size();
    ed->hashSetOnFind << qMakePair(P, ed2kParts(r.data));
    const QList<SearchSource> srcs = r.add(ed, t.root, t);
    env.engineUp();
    FileHashes h = hashesOf(r.data, 2);
    h.aich = t.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 46.bin"), sz, h, srcs));
    QTRY_VERIFY_WITH_TIMEOUT(ed->served(r.poison) >= StrikeRace::parts * B, 60000);   // every block 7, wrong
    r.grant(ed, r.others);
    int honestMost = 0;   // the most strikes the honest source had at once
    QElapsedTimer clock;
    clock.start();
    auto watch = [&] {
        const QVariantMap d = env.engine->debugInfo(id);
        honestMost = qMax(honestMost, srcInfo(d, QStringLiteral("honest")).strikes);
        return d;
    };
    while (clock.elapsed() < 120000) {   // every part fails (none can verify yet); or the honest source is struck
        const QVariantMap d = watch();
        if (d.value(QStringLiteral("unitFailures")).toInt() >= StrikeRace::parts || honestMost > 0) break;
        QTest::qWait(20);
    }
    const int failedFirst = env.engine->debugInfo(id).value(QStringLiteral("unitFailures")).toInt();
    r.grant(ed, {});   // now the parts can verify, with block 7 from the honest source
    while (env.engine->transfer(id).state != TransferState::Completed && clock.elapsed() < 180000) {
        const QVariantMap d = watch();
        if (srcInfo(d, QStringLiteral("honest")).banned) break;
        QTest::qWait(50);
    }
    const bool done = env.waitDone(id, 1000);
    const QVariantMap dbg = watch();
    report("strike race (every part fails before any verifies)", sz, served(ed), dbg);
    const SrcInfo pi = srcInfo(dbg, QStringLiteral("poison")), hi = srcInfo(dbg, QStringLiteral("honest"));
    qInfo("race: done %d; failed before any verified %d; poisoner banned %d strikes %d; honest banned %d strikes %d (at most %d); "
          "unit failures %d", int(done), failedFirst, int(pi.banned), pi.strikes, int(hi.banned), hi.strikes, honestMost,
          dbg.value(QStringLiteral("unitFailures")).toInt());
    QCOMPARE(honestMost, 0);   // [aich-616] r4 (on d7e6bae: struck at every failure, banned at the third)
    QCOMPARE(failedFirst, int(StrikeRace::parts));   // the race happened: every part failed before any verified
    QVERIFY2(!hi.banned, "the honest source was banned on strikes the black box would have forgiven");
    QVERIFY(pi.banned);
    QVERIFY2(done, qPrintable(env.info(id).statusText));
    QCOMPARE(dbg.value(QStringLiteral("unitFailures")).toInt(), int(StrikeRace::parts));   // each part failed once: its block 7 again came right
    QCOMPARE(readFile(env.info(id).savePath), r.data);
}

// [aich-616] r4 the same setup without a trusted root (the strike on proof is kept to parts AICH works on): nothing
// changes from 6.15, a strike at each failure for every sender of the part.
// [aich-616] macfix no part can verify before the poisoner is banned (StrikeRace: the honest source never gets block
// 7), so the black box cannot judge first: both senders are struck at each failure and banned at the third (6.15's
// coarse rule without a root; the honest source with it)
void TstEngineAich::strikeRaceWithoutRoot()
{
    Env env(QStringLiteral("aich-race-noroot"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const StrikeRace r;
    ed->hashSetOnFind << qMakePair(P, ed2kParts(r.data));
    const QList<SearchSource> srcs = r.add(ed, QByteArray(), AichTree());
    env.engineUp();
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 49.bin"), r.data.size(), hashesOf(r.data, 2), srcs));
    QTRY_VERIFY_WITH_TIMEOUT(ed->served(r.poison) >= StrikeRace::parts * B, 60000);
    r.grant(ed, r.others);
    QElapsedTimer clock;
    clock.start();
    int failuresAtBan = -1, last = 0;
    SrcInfo pi, hi;
    while (clock.elapsed() < 120000) {
        const QVariantMap d = env.engine->debugInfo(id);
        const int f = d.value(QStringLiteral("unitFailures")).toInt();
        pi = srcInfo(d, QStringLiteral("poison"));
        hi = srcInfo(d, QStringLiteral("honest"));
        if (f != last) {   // the rule at every step: each sender one strike per failed part
            QCOMPARE(pi.strikes, f);
            QCOMPARE(hi.strikes, f);
            last = f;
        }
        if (pi.banned) {
            failuresAtBan = f;
            break;
        }
        if (f >= StrikeRace::parts) break;
        QTest::qWait(10);
    }
    qInfo("without a root: the poisoner banned at %d unit failures (strikes %d); honest banned %d strikes %d", failuresAtBan,
          pi.strikes, int(hi.banned), hi.strikes);
    QCOMPARE(failuresAtBan, 3);
    QCOMPARE(pi.strikes, 3);
    QCOMPARE(hi.strikes, 3);
}

// [aich-616] r4 the case the "OneSender" rule must not reach with two senders: a wrong root W built from what "y" sends
// (y alone has blocks 0 to 9 of part 1 and sends block 4 wrong once; W proves that block) and wrong in block 10, which
// only the honest "h" has (h has everything but y's blocks). The recovery keeps y's block 4 and finds block 10 bad; h
// fetches it again (its first sender), the part fails again: every bad block came again from its first sender, the
// kept bytes came from two: Again, nobody blamed; then off, the whole part by MD4 alone. h may never be banned, y only
// on the proof of the black box (never by the isolation rule a single sender gets)
void TstEngineAich::againTwoSendersNobodyBanned()
{
    Env env(QStringLiteral("aich-again2"));
    tune(env);
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 6201);
    const qint64 sz = data.size();
    QByteArray wCopy = data;
    for (qint64 k = P + 4 * B + 7; k < P + 4 * B + 57; ++k) wCopy[int(k)] = char(wCopy.at(int(k)) ^ 0x5a);   // as y sends it
    for (qint64 k = P + 10 * B; k < P + 10 * B + 50; ++k) wCopy[int(k)] = char(wCopy.at(int(k)) ^ 0x33);
    const AichTree w = aichOf(wCopy);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig y, hc;
    y.data = hc.data = data;
    y.pref = hc.pref = 1 << 20;
    y.bytesPerSec = hc.bytesPerSec = 32 << 20;
    y.avail = {{P, P + 10 * B}};
    y.corrupt = {{P + 4 * B + 7, P + 4 * B + 57}};
    y.corruptOnce = true;
    hc.avail = {{0, P}, {P + 10 * B, sz}};
    y.aichRoot = w.root;
    y.aichAnswer = [sz, w](qint64 part) { return entriesOf(sz, part, w); };
    const SearchSource sy = ed->addSource(QStringLiteral("ed2k://y"), y, QStringLiteral("y"));
    const SearchSource sh = ed->addSource(QStringLiteral("ed2k://h"), hc, QStringLiteral("h"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = w.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 50.bin"), sz, h, {sy, sh}));
    QTRY_VERIFY_WITH_TIMEOUT(env.engine->debugInfo(id).value(QStringLiteral("verified")).toLongLong() == sz
                                 || srcInfo(env.engine->debugInfo(id), QStringLiteral("|h")).banned,
                             60000);
    QVERIFY2(!srcInfo(env.engine->debugInfo(id), QStringLiteral("|h")).banned, "h, honest, was banned");
    QTest::qWait(300);   // the black box's verdict
    const QVariantMap dbg = env.engine->debugInfo(id);
    report("kept blocks fail again, two senders, each bad block from its first sender (wrong root)", sz, served(ed), dbg);
    QString yWhy;
    for (const QVariant &v : dbg.value(QStringLiteral("sources")).toList())
        if (v.toMap().value(QStringLiteral("key")).toString().contains(QStringLiteral("|y"))) yWhy = v.toMap().value(QStringLiteral("why")).toString();
    qInfo("again2: y banned %d (%s) strikes %d; h banned %d strikes %d; recoveries %d", int(srcInfo(dbg, QStringLiteral("|y")).banned),
          qPrintable(yWhy), srcInfo(dbg, QStringLiteral("|y")).strikes, int(srcInfo(dbg, QStringLiteral("|h")).banned),
          srcInfo(dbg, QStringLiteral("|h")).strikes, dbg.value(QStringLiteral("aichRecoveries")).toInt());
    QVERIFY(dbg.value(QStringLiteral("aichOff")).toBool());
    QVERIFY2(dbg.value(QStringLiteral("aichRecoveries")).toInt() >= 2, "the row did not reach the Again case");
    QVERIFY2(!srcInfo(dbg, QStringLiteral("|h")).banned, "h, honest, was banned");
    QCOMPARE(srcInfo(dbg, QStringLiteral("|h")).strikes, 0);
    QVERIFY2(!yWhy.contains(QStringLiteral("isolated")), qPrintable(QStringLiteral("y was banned as a single sender: ") + yWhy));
    env.engineDown(true);
    QCOMPARE(readFile(dbg.value(QStringLiteral("partPath")).toString()).left(int(sz)), data);
}

// [rev-aich-616] r4 reviewer: M1's consequence, with the strike on proof. The setup of revR3PartialHolderStruck(true)
// (a right root; "liar" sends block 7 of part 0 wrong every time and is the only ready source with the whole of part 0;
// "honest" has the second half of part 0 and part 1, everything after 8 s), and the honest source makes ONE transfer
// error, in part 2, which only it has and fetches after 8 s, i.e. after the liar switched AICH off for the download
// (Again, fallback, Off at about 1 s). The failure of part 2 strikes nobody (proofOnly: the root is still trusted), but
// with AICH off no recovery cuts its black box at the blocks: at the verify the coarse entry ("any bad byte") bans the
// honest source for its one bad byte. With AICH on the same error costs one block and, under 32 %, one strike
// (Without a root, i.e. 6.15's rule, the same honest source is banned the same way: no worse than 6.15. It is the
// consequence of M1 the 6.17 note of revR3LiarAloneHolderSwitchesOff names, "a black box per block for every eD2k
// failure": QEXPECT_FAIL it with that note if 6.16 keeps M1 as a known limit)
void TstEngineAich::revR4OffThenOneTransferError()
{
    Env env(QStringLiteral("rev4-aich-off-error"));
    tune(env);
    env.tuning.requestTimeoutMs = 3000;
    auto *ed = env.addPlugin(Net::ED2K, NetworkPlugin::CanFetchRanges | NetworkPlugin::CanFindSources);
    const QByteArray data = randomBytes(3 * P + 4321, 6291);
    const qint64 sz = data.size();
    const AichTree t = aichOf(data);
    ed->hashSetOnFind << qMakePair(P, ed2kParts(data));
    SourceConfig liar, honest;
    liar.data = honest.data = data;
    liar.pref = honest.pref = 1 << 20;
    liar.bytesPerSec = 8 << 20;
    honest.bytesPerSec = 32 << 20;
    liar.avail = {{0, 2 * P}};
    liar.corrupt = {{7 * B + 3, 7 * B + 4}};   // always
    honest.avail = {{P / 2, 2 * P}};
    honest.availAllAfterMs = 8000;
    honest.corrupt = {{2 * P + 9 * B + 5, 2 * P + 9 * B + 6}};   // one transfer error in part 2
    honest.corruptOnce = true;
    liar.aichRoot = honest.aichRoot = t.root;
    liar.aichAnswer = honest.aichAnswer = [sz, t](qint64 part) { return entriesOf(sz, part, t); };
    const SearchSource sl = ed->addSource(QStringLiteral("ed2k://liar"), liar, QStringLiteral("liar"));
    const SearchSource sh = ed->addSource(QStringLiteral("ed2k://honest"), honest, QStringLiteral("honest"));
    env.engineUp();
    FileHashes h = hashesOf(data, 2);
    h.aich = t.root;
    const QString id = env.engine->download(req(QStringLiteral("Sample Show - Episode 51.bin"), sz, h, {sl, sh}));
    QElapsedTimer clock;
    clock.start();
    bool honestBanned = false;
    qint64 offAtMs = -1;
    while (clock.elapsed() < 45000) {
        QTest::qWait(100);
        const QVariantMap d = env.engine->debugInfo(id);
        if (srcInfo(d, QStringLiteral("honest")).banned) honestBanned = true;
        if (offAtMs < 0 && d.value(QStringLiteral("aichOff")).toBool()) offAtMs = clock.elapsed();
        if (env.info(id).state == TransferState::Completed) break;
    }
    QTest::qWait(500);
    const QVariantMap dbg = env.engine->debugInfo(id);
    if (srcInfo(dbg, QStringLiteral("honest")).banned) honestBanned = true;
    report("rev r4 liar switches AICH off, then one honest transfer error", sz, served(ed), dbg);
    qInfo("rev r4 off+error: AICH off %d (at %lld ms); liar banned %d strikes %d; honest banned %d strikes %d; done %d; status %s",
          int(dbg.value(QStringLiteral("aichOff")).toBool()), offAtMs, int(srcInfo(dbg, QStringLiteral("liar")).banned),
          srcInfo(dbg, QStringLiteral("liar")).strikes, int(honestBanned), srcInfo(dbg, QStringLiteral("honest")).strikes,
          int(env.info(id).state == TransferState::Completed), qPrintable(env.info(id).statusText));
    QVERIFY2(offAtMs >= 0 && offAtMs < 8000, "the row did not reach its case: AICH was not switched off before part 2");
    // [aich-616] r4 known limit of 6.16 (M-1, the consequence of M1; the same in 6.15): with AICH off the black box stays
    // coarse and one bad byte bans. 6.17: a black box per 180 KiB block for every eD2k failure, AICH off per unit
    QEXPECT_FAIL("", "6.17: AICH off per unit, black box per block for every eD2k failure", Continue);
    QVERIFY2(!honestBanned, "an honest source was banned for one transfer error after a liar switched AICH off (coarse black box)");
}

QTEST_GUILESS_MAIN(TstEngineAich)
#include "tst_engine_aich.moc"

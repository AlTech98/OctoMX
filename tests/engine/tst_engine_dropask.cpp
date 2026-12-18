// SPDX-License-Identifier: GPL-3.0-or-later
// [drop-612] The engine's asks to drop unwanted files of a torrent (Download::lookForUnwanted, askDropComplete), with the
// fake backend: it records each dropFiles() and answers only when the test says so ("nothing now", a new dropSerial).
//  * completeAskedWhileOpen: "complete ones too" asked while the drop of the completion is not answered yet is
//    remembered and asked when that one is answered (before, it was lost: the complete file stayed for good).
// Generated content, invented names.
#include <QtTest/QTest>

#include "engine_env.h"

using namespace mx;
using namespace mx::etest;

namespace {
constexpr int kPiece = 16384;
}

class TstEngineDropAsk : public QObject {
    Q_OBJECT
private slots:
    void completeAskedWhileOpen();
};

void TstEngineDropAsk::completeAskedWhileOpen()
{
    Env env(QStringLiteral("dropask-open"));
    FakeTorrentBackend be;
    // keep.bin (wanted), done.bin (complete, unticked), part.bin (two pieces, unticked); on piece edges, so a piece of
    // one file writes nothing into another
    const QByteArray keep = randomBytes(4 * kPiece, 9101), done = randomBytes(3 * kPiece, 9102), part = randomBytes(6 * kPiece, 9103);
    const QString tid = be.makeTorrent(QStringLiteral("Sample Show"), {{QStringLiteral("keep.bin"), keep}, {QStringLiteral("done.bin"), done},
                                                                      {QStringLiteral("part.bin"), part}}, kPiece);
    be.known[tid].peers = 1;   // pieces come only when the test gives them (no peerPiecesPerTick)
    env.engineUp(&be);
    const QString id = env.engine->downloadUri(QStringLiteral("magnet:?xt=urn:btih:%1&dn=Sample%20Show").arg(tid));
    QVERIFY(!id.isEmpty());
    QVERIFY(QTest::qWaitFor([&] { return be.active.contains(tid) && be.active.value(tid).metadata; }, 10000));
    QTest::qWait(500);   // the engine has seen the metadata (its record of the files it makes)
    auto give = [&](int from, int to) {
        for (int p = from; p <= to; ++p) be.completePiece(be.active[tid], p);
    };
    give(4, 6);    // done.bin
    give(7, 8);    // two pieces of part.bin
    const QString dir = env.root + QStringLiteral("/incoming/Sample Show");
    QVERIFY(QTest::qWaitFor([&] { return QFileInfo(dir + QStringLiteral("/done.bin")).size() == done.size(); }, 10000));
    env.engine->setWantedFiles(id, {0});
    QVERIFY(QTest::qWaitFor([&] { return be.active.value(tid).wanted == QList<int>{0}; }, 10000));
    // a drop while it runs may be asked first: answered "nothing now"
    QTest::qWait(1500);
    for (int i = 0; i < be.drops.size(); ++i) be.answerDrop(tid);
    const int before = int(be.drops.size());
    give(0, 3);    // keep.bin: complete, the completion asks for part.bin
    QVERIFY(env.waitDone(id, 20000));
    QVERIFY2(QTest::qWaitFor([&] { return be.drops.size() > before; }, 15000), "no drop asked at the completion");
    QCOMPARE(be.drops.last().second, QList<int>{2});   // done.bin is complete: it stays unless asked for
    // the user ticks "complete ones too" while that drop is not answered yet
    const QHash<int, QPair<qint64, qint64>> shown = env.engine->unwantedFileStamps(id);
    QVERIFY(shown.contains(1));
    env.engine->dropCompleteUnwanted(id, shown);
    QTest::qWait(1500);
    QCOMPARE(int(be.drops.size()), before + 1);   // not while one is open
    be.answerDrop(tid);   // nothing now
    const bool asked = QTest::qWaitFor([&] {
        for (int i = before + 1; i < be.drops.size(); ++i)
            if (be.drops.at(i).second.contains(1)) return true;
        return false;
    }, 15000);
    QVERIFY2(asked, "the complete file was not asked for after the open drop was answered");
}

QTEST_MAIN(TstEngineDropAsk)
#include "tst_engine_dropask.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [part-612] BitTorrent plugin: a file ticked while libtorrent's part file holds a piece it shares with a wanted file
// only in part, with real libtorrent sessions on 127.0.0.1. Generated content, invented names. A torrent of three files,
// "Sample Show/a.bin", "b.bin", "c.bin", 64 KiB pieces (4 blocks); piece 3 holds the end of a and the start of b.
// The downloader fetched a only: the part of piece 3 that is b's lies in the part file (.<id>.parts), its slot the
// last one there. Then the downloader stops with that piece unfinished: only its first block in the part file (the slot
// ends 48 KiB short) and no resume data (libtorrent checks at the start: piece 3 is not had). libtorrent 2.1's
// part_file::export_file reads a whole slot when b is ticked, the read ends short ("file too short"), the torrent
// stops with that error and every later try of the priorities ends the same way.
//   * tickWithShortSlot: b ticked: no error stays, b counts nothing before a peer sends it (the zeros of the repair are
//     not data), then comes from the seeder whole, a is unchanged;
//   * triesRunOut: the part file is not grown (MX_TEST_PART_PAD=still): after 3 repairs the error stays and says so;
//     the user's Resume tries again and b comes whole.
// A row of 6.11 that is in this error already: tests/engine/tst_engine_partfile.cpp.
#include <QtCore/QScopeGuard>
#include <QtCore/QtEndian>

#include "bt_test_util.h"

using namespace bttest;

namespace {
constexpr int kPiece = 64 * 1024;
const QString kTop = QStringLiteral("Sample Show");

struct Pack {
    QString root, src, seedDir, dl, sProfile, dProfile, id;
    QByteArray tor;
    QString file(const QString &dir, const QString &name) const { return dir + QLatin1Char('/') + kTop + QLatin1Char('/') + name; }
    QString parts() const { return dl + QStringLiteral("/.") + id + QStringLiteral(".parts"); }
    QString resume() const { return dProfile + QStringLiteral("/bt/torrents/") + id + QStringLiteral(".fastresume"); }
};

Pack makePack(const QString &name)
{
    Pack p;
    p.root = freshDir(name);
    p.src = p.root + QStringLiteral("/src");
    makeFile(p.file(p.src, QStringLiteral("a.bin")), 3 * kPiece + 5000, 21);
    makeFile(p.file(p.src, QStringLiteral("b.bin")), 9 * kPiece + 777, 22);
    makeFile(p.file(p.src, QStringLiteral("c.bin")), 5 * kPiece + 31, 23);
    p.tor = makeTorrent(p.src + QLatin1Char('/') + kTop, kPiece);
    p.id = infoHashOf(p.tor);
    p.seedDir = p.root + QStringLiteral("/seed");
    QDir().mkpath(p.seedDir + QLatin1Char('/') + kTop);
    for (const QString &f : {QStringLiteral("a.bin"), QStringLiteral("b.bin"), QStringLiteral("c.bin")})
        QFile::copy(p.file(p.src, f), p.file(p.seedDir, f));
    p.dl = p.root + QStringLiteral("/dl");
    p.sProfile = p.root + QStringLiteral("/s");
    p.dProfile = p.root + QStringLiteral("/d");
    return p;
}

bool idle(Node &n, const QString &id, int ms = 30000)
{
    return QTest::qWaitFor([&] {
        const mx::TorrentSnapshot s = n.snap(id);
        return s.hasMetadata && s.state != mx::TransferState::Verifying;
    }, ms);
}

// libtorrent's part file: num_pieces and piece_size (big endian), then a slot per piece (-1: none), the header rounded
// up to 1 KiB, then the slots of piece_size each. The slot of `piece`, or -1
int slotOf(const QString &parts, int piece, int numPieces, qint64 *header)
{
    QFile f(parts);
    if (!f.open(QIODevice::ReadOnly)) return -1;
    *header = ((2 + qint64(numPieces)) * 4 + 1023) & ~qint64(1023);
    const QByteArray h = f.read(*header);
    if (h.size() < *header || qFromBigEndian<quint32>(h.constData()) != quint32(numPieces) || qFromBigEndian<quint32>(h.constData() + 4) != quint32(kPiece))
        return -1;
    return qFromBigEndian<qint32>(h.constData() + 8 + 4 * piece);
}

// the downloader fetched a (b and c unwanted), stopped; its part file keeps only the first block of piece 3, and it has
// no resume data. Starts it again (no peer): piece 3 is not had
bool shortSlot(const Pack &p, Node &s, std::unique_ptr<Node> &d)
{
    d = std::make_unique<Node>(p.dProfile);
    d->create();
    if (!d->start()) return false;
    QString err;
    if (d->be->addTorrent(QString(), p.tor, p.dl, false, {0}, &err) != p.id) return false;
    d->ctl->addPeer(p.id, s.endpoint());
    if (!QTest::qWaitFor([&] { return d->snap(p.id).files.value(0).done == 3 * kPiece + 5000; }, 60000)) return false;
    if (!idle(*d, p.id)) return false;
    const int numPieces = d->snap(p.id).numPieces;
    d->destroy();
    qint64 header = 0;
    const int slot = slotOf(p.parts(), 3, numPieces, &header);
    QFileInfo fi(p.parts());
    if (slot < 0 || fi.size() != header + qint64(slot + 1) * kPiece) {   // piece 3's slot, the last one
        qWarning("part file: slot %d, size %lld", slot, qint64(fi.size()));
        return false;
    }
    QFile f(p.parts());
    if (!f.open(QIODevice::ReadWrite) || !f.resize(header + qint64(slot) * kPiece + 16384)) return false;
    f.close();
    if (!QFile::remove(p.resume())) return false;
    d = std::make_unique<Node>(p.dProfile);
    d->create();
    if (!d->start()) return false;
    d->be->setWantedFiles(p.id, {0});   // the engine's wish at the start (no resume data: libtorrent wants every file)
    if (!idle(*d, p.id, 60000) || !QTest::qWaitFor([&] { return d->snap(p.id).files.value(1).priority == 0; }, 10000)) return false;
    const mx::TorrentSnapshot x = d->snap(p.id);
    if (x.have.size() != numPieces || x.have.testBit(3) || !x.have.testBit(2)) {
        qWarning("after the check: %d pieces, piece 3 %d", int(x.have.size()), int(x.have.size() > 3 && x.have.testBit(3)));
        return false;
    }
    return true;
}

// b ticked: the row never stays in an error, b comes whole from the seeder, a is unchanged
void tickedAndWhole(const Pack &p, Node &s, Node &d)
{
    QElapsedTimer t;
    t.start();
    bool error = false;
    while (t.elapsed() < 8000) {   // libtorrent's priority job runs in ms; a repair ends in a second
        QTest::qWait(100);
        error = d.snap(p.id).state == mx::TransferState::Error;
    }
    QVERIFY2(!error, qPrintable(QStringLiteral("the row stays in an error: ") + d.snap(p.id).errorText));
    // the zeros are not data: piece 3 is not had and nothing of b counts as done before a peer sent it
    QVERIFY(!d.snap(p.id).have.testBit(3));
    QCOMPARE(d.snap(p.id).files.value(1).done, qint64(0));
    QCOMPARE(d.snap(p.id).files.value(1).priority, 4);
    d.ctl->addPeer(p.id, s.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return d.snap(p.id).files.value(1).done == 9 * kPiece + 777; }, 60000),
             qPrintable(QStringLiteral("b: %1 bytes, %2").arg(d.snap(p.id).files.value(1).done).arg(d.snap(p.id).errorText)));
    QVERIFY(idle(d, p.id));
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("b.bin"))), sha1File(p.file(p.src, QStringLiteral("b.bin"))));
    QCOMPARE(sha1File(p.file(p.dl, QStringLiteral("a.bin"))), sha1File(p.file(p.src, QStringLiteral("a.bin"))));
    QVERIFY(d.snap(p.id).have.testBit(3));
}
} // namespace

class TstBtPartfile : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { mx::registerMetaTypes(); }
    void tickWithShortSlot();
    void triesRunOut();
};

void TstBtPartfile::tickWithShortSlot()
{
    const Pack p = makePack(QStringLiteral("part-short"));
    Node s(p.sProfile);
    s.create();
    QVERIFY(s.start());
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), p.tor, p.seedDir, false, {}, &err), p.id);
    QVERIFY(QTest::qWaitFor([&] { return s.snap(p.id).finished; }, 30000));
    std::unique_ptr<Node> d;
    QVERIFY(shortSlot(p, s, d));
    d->be->setWantedFiles(p.id, {0, 1});
    tickedAndWhole(p, s, *d);
}

void TstBtPartfile::triesRunOut()
{
    const Pack p = makePack(QStringLiteral("part-out"));
    Node s(p.sProfile);
    s.create();
    QVERIFY(s.start());
    QString err;
    QCOMPARE(s.be->addTorrent(QString(), p.tor, p.seedDir, false, {}, &err), p.id);
    QVERIFY(QTest::qWaitFor([&] { return s.snap(p.id).finished; }, 30000));
    std::unique_ptr<Node> d;
    QVERIFY(shortSlot(p, s, d));
    {
        qputenv("MX_TEST_PART_PAD", "still");
        const auto unset = qScopeGuard([] { qunsetenv("MX_TEST_PART_PAD"); });
        d->be->setWantedFiles(p.id, {0, 1});
        QVERIFY2(QTest::qWaitFor([&] { return d->snap(p.id).errorText.contains(QLatin1String("tried 3 times")); }, 20000),
                 qPrintable(d->snap(p.id).errorText));
        QTest::qWait(3000);   // no fourth repair: it stays and says why
        const mx::TorrentSnapshot x = d->snap(p.id);
        QCOMPARE(x.state, mx::TransferState::Error);
        QVERIFY2(x.errorText.contains(QLatin1String("tried 3 times")) && x.errorText.contains(QLatin1String("file too short")), qPrintable(x.errorText));
    }
    d->be->resumeTorrent(p.id);   // the user's Resume: tried again, with the repair
    tickedAndWhole(p, s, *d);
}

QTEST_GUILESS_MAIN(TstBtPartfile)
#include "tst_bt_partfile.moc"

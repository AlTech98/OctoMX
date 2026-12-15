// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-1] issue 25: the uploads list shows every upload, one row per user (BitTorrent peers included),
// with that user's own speed. Real BitTorrent sessions on 127.0.0.1: A seeds a two-file torrent and sends
// to two leechers; its rows go through the core's UploadTracker into the uploads list model.
//   * one row per peer, network BT, each with its own rate in Rate and Up Speed (the tool tip says so);
//   * a peer that stops halfway and later goes on is a running row again: before, the next row of the
//     same peer had the id of the ended one and the core dropped every report of it, so the list showed
//     "Stopped (Idle)" (and nothing at all once that row was cleared) while A sent; its bytes are only
//     those of the new upload (libtorrent goes on counting from what it sent the peer before);
//   * a peer that has what it wanted ends its row.
#include <QtCore/QElapsedTimer>
#include <QtTest/QtTest>
#include <QtWidgets/QApplication>

#include "bt_test_util.h"
#include "core/upload_tracker.h"
#include "mx/settings_keys.h"
#include "ui/kit/format.h"
#include "ui/kit/theme.h"
#include "ui/models/transfer_model.h"

using namespace bttest;
using namespace mx;
using namespace mx::ui;

namespace {
int fileIndex(const QByteArray &torrent, const QString &suffix)
{
    lt::error_code ec;
    const lt::add_torrent_params p = lt::load_torrent_buffer(lt::span<char const>(torrent.constData(), torrent.size()), ec,
                                                              lt::load_torrent_limits{});
    if (!p.ti)
        return -1;
    for (int i = 0; i < p.ti->num_files(); ++i)
        if (QString::fromStdString(p.ti->layout().file_path(lt::file_index_t(i))).endsWith(suffix))
            return i;
    return -1;
}
} // namespace

class TstIss1Uploads : public QObject {
    Q_OBJECT
    SimpleSettings m_settings;

    static QList<TransferInfo> running(const UploadTracker &tr)
    {
        QList<TransferInfo> out;
        for (const TransferInfo &t : tr.uploads())
            if (t.state == TransferState::Transferring && t.rateUpBps > 0)
                out << t;
        return out;
    }

private slots:
    void initTestCase() { registerMetaTypes(); }

    void onePerPeerWithItsOwnSpeed()
    {
        const QString root = freshDir(QStringLiteral("iss1-uploads"));
        const QString bundle = root + QStringLiteral("/share/Big Buck Bunny");
        makeFile(bundle + QStringLiteral("/one.bin"), 3 * 1024 * 1024 + 7, 21);
        makeFile(bundle + QStringLiteral("/two.bin"), 3 * 1024 * 1024 + 3, 22);
        const QByteArray tor = makeTorrent(bundle, 64 * 1024);
        const QString id = infoHashOf(tor);
        const int one = fileIndex(tor, QStringLiteral("one.bin")), two = fileIndex(tor, QStringLiteral("two.bin"));
        QVERIFY(!id.isEmpty() && one >= 0 && two >= 0);

        Node a(root + QStringLiteral("/a")), b1(root + QStringLiteral("/b1"), true), b2(root + QStringLiteral("/b2"), true);
        a.create();
        b1.create();
        b2.create();
        QVERIFY(a.start() && b1.start() && b2.start());
        UploadTracker tracker(&m_settings);
        tracker.attach(a.plugin.get());
        TransferModel ups(nullptr, true), downs(nullptr, false);
        connect(&tracker, &UploadTracker::uploadAdded, &ups, &TransferModel::addTransfer);
        connect(&tracker, &UploadTracker::uploadChanged, &ups, &TransferModel::updateTransfer);
        connect(&tracker, &UploadTracker::uploadRemoved, &ups, &TransferModel::removeTransfer);

        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/share"), false, {}, &err), id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));
        // the leechers want one.bin, slowly; A connects to them (so it sees their listening ports)
        for (Node *b : {&b1, &b2}) {
            b->ctl->setRateLimits(256 * 1024, 0);
            QCOMPARE(b->be->addTorrent(QString(), tor, root + QStringLiteral("/dl-") + QFileInfo(b->profile).fileName(), false, {one},
                                       &err),
                     id);
            QVERIFY(QTest::qWaitFor([&] { return b->added.contains(id); }, 5000));
            a.ctl->addPeer(id, b->endpoint());
        }

        // two rows, one per peer, each with its own speed
        QVERIFY2(QTest::qWaitFor([&] { return running(tracker).size() == 2; }, 30000), qPrintable(QString::number(tracker.uploads().size())));
        const QList<TransferInfo> rows = running(tracker);
        QVERIFY(rows[0].peer.address != rows[1].peer.address);
        QCOMPARE(ups.transferCount(), 2);
        for (const TransferInfo &t : rows) {
            QCOMPARE(t.peer.net, Net::BitTorrent);
            const int r = ups.rowOfId(t.id);
            QVERIFY(r >= 0);
            QCOMPARE(ups.data(ups.index(r, transfers::USpeed), Qt::DisplayRole).toString(), QStringLiteral("BT"));
            const TransferInfo shown = ups.transferAt(r);
            QCOMPARE(ups.data(ups.index(r, transfers::URate), Qt::DisplayRole).toString(), fmt::rate(shown.rateUpBps));
            QCOMPARE(ups.data(ups.index(r, transfers::DFileUp), Qt::DisplayRole).toString(), fmt::rate(shown.rateUpBps));
            QVERIFY(shown.rateUpBps <= 300 * 1024);   // the leecher's own limit, not the total of the two
        }
        QVERIFY2(ups.summaryText().startsWith(QStringLiteral("2 uploads to 2 users at ")), qPrintable(ups.summaryText()));
        // the tool tips say what the column holds in each list
        QCOMPARE(ups.headerData(transfers::DFileUp, Qt::Horizontal, Qt::ToolTipRole).toString(),
                 QStringLiteral("How fast this upload goes now, to this user on this network"));
        QVERIFY(downs.headerData(transfers::DFileUp, Qt::Horizontal, Qt::ToolTipRole).toString().contains(QStringLiteral("everybody")));
        QVERIFY(ups.headerData(transfers::DSession, Qt::Horizontal, Qt::ToolTipRole).toString().contains(QStringLiteral("of this file")));

        // rows are found by address: A dialled b1 and b2, so a row has the peer's listening port
        auto rowOf = [&](const Node &n) {
            for (const TransferInfo &t : tracker.uploads())
                if (t.peer.address == n.endpoint()) return t;
            return TransferInfo();
        };
        auto rowsText = [&] {
            QStringList v;
            for (const TransferInfo &t : tracker.uploads())
                v << QStringLiteral("%1 %2 %3 %4 %5").arg(t.id.section(QLatin1Char(':'), -1), t.peer.address, t.statusText).arg(t.done).arg(t.rateUpBps);
            return v.join(QStringLiteral(" | "));
        };

        // b1 stops halfway: its row ends
        const QString firstId = rowOf(b1).id;
        QVERIFY2(!firstId.isEmpty(), qPrintable(rowsText()));
        b1.be->pauseTorrent(id);
        QVERIFY2(QTest::qWaitFor([&] { return rowOf(b1).id == firstId && rowOf(b1).state != TransferState::Transferring; }, 40000),
                 qPrintable(rowsText()));
        const qint64 hadAtPause = b1.snap(id).totalDone;
        QVERIFY(hadAtPause < 3 * 1024 * 1024);
        qInfo("first row of b1 ended: %s, %lld bytes", qPrintable(rowOf(b1).statusText), rowOf(b1).done);

        // b1 goes on, now also for two.bin, which only A has (b2 may give it the rest of one.bin): a new running
        // row (b1 dials A, or A dials b1, on a new link: libtorrent goes on counting from what it sent b1 before,
        // and that is not this upload's)
        QSet<QString> before;
        for (const TransferInfo &t : tracker.uploads()) before.insert(t.id);
        auto newRow = [&] {
            for (const TransferInfo &t : tracker.uploads())
                if (!before.contains(t.id) && t.state == TransferState::Transferring && t.rateUpBps > 0) return t;
            return TransferInfo();
        };
        b1.be->setWantedFiles(id, {one, two});
        b1.be->resumeTorrent(id);
        QElapsedTimer dial;
        QVERIFY2(QTest::qWaitFor([&] {
                     if (!dial.isValid() || dial.elapsed() > 5000) {
                         a.ctl->addPeer(id, b1.endpoint());
                         b1.ctl->addPeer(id, a.endpoint());
                         dial.start();
                     }
                     return !newRow().id.isEmpty();
                 }, 120000),   // libtorrent dials a peer it was linked to again after min_reconnect_time (60 s)
                 qPrintable(QStringLiteral("%1; b1: %2 bytes, %3 peers, %4; A: %5 peers, %6")
                                .arg(rowsText())
                                .arg(b1.snap(id).totalDone)
                                .arg(b1.snap(id).peers + b1.snap(id).seeds)
                                .arg(b1.snap(id).statusText)
                                .arg(a.snap(id).peers + a.snap(id).seeds)
                                .arg(a.snap(id).statusText)));
        const TransferInfo again = newRow();
        QVERIFY(again.id != firstId);
        const qint64 sinceResume = b1.snap(id).totalDone - hadAtPause;   // read after: it only grows
        QVERIFY2(again.done > 0 && again.done <= sinceResume + 512 * 1024,
                 qPrintable(QStringLiteral("%1 bytes, b1 got %2 since; %3").arg(again.done).arg(sinceResume).arg(rowsText())));
        const int r = ups.rowOfId(again.id);
        QVERIFY(r >= 0);
        QCOMPARE(ups.data(ups.index(r, transfers::DFileUp), Qt::DisplayRole).toString(), fmt::rate(ups.transferAt(r).rateUpBps));
        qInfo("second row of b1: %s, %s", qPrintable(again.statusText), qPrintable(fmt::rate(again.rateUpBps)));

        // b2 has what it wanted: its row ends
        QVERIFY(QTest::qWaitFor([&] { return b2.finished.contains(id); }, 60000));
        QVERIFY2(QTest::qWaitFor([&] { return !rowOf(b2).id.isEmpty() && rowOf(b2).state != TransferState::Transferring; }, 40000),
                 qPrintable(rowsText()));
        qInfo("row of b2 ended: %s, %lld bytes", qPrintable(rowOf(b2).statusText), rowOf(b2).done);

        // b1 has everything: when all is quiet, the rows together hold what A sent, no byte twice (a row that
        // ends at a closed link misses what went in its last second: a little less is right)
        QVERIFY(QTest::qWaitFor([&] { return b1.finished.contains(id); }, 60000));
        QVERIFY2(QTest::qWaitFor([&] { return running(tracker).isEmpty(); }, 40000), qPrintable(rowsText()));
        QTest::qWait(2000);
        qint64 sum = 0;
        for (const TransferInfo &t : tracker.uploads()) sum += t.done;
        const qint64 sent = a.snap(id).uploadedSession;
        QVERIFY2(sent > 3 * 1024 * 1024 && sum <= sent + 64 * 1024 && sum >= sent - sent / 10,
                 qPrintable(QStringLiteral("rows %1, A sent %2; %3").arg(sum).arg(sent).arg(rowsText())));
    }
    // [iss-48] issue 48: in the uploads list Down Speed of a BitTorrent row is how fast that peer sends to us now, its
    // own figure, as Up Speed is since issue 25. Uploaded and Ratio stay the file's; a row of another network keeps
    // the file's Down Speed. A has the first file of a torrent and B the second: each sends the other what it has.
    void peerDownSpeed()
    {
        const QString root = freshDir(QStringLiteral("iss48-downspeed"));
        const QString src = root + QStringLiteral("/src/Big Buck Bunny");
        makeFile(src + QStringLiteral("/one.bin"), 3 * 1024 * 1024 + 7, 31);
        makeFile(src + QStringLiteral("/two.bin"), 3 * 1024 * 1024 + 3, 32);
        const QByteArray tor = makeTorrent(src, 64 * 1024);
        const QString id = infoHashOf(tor);
        QVERIFY(!id.isEmpty());
        QDir().mkpath(root + QStringLiteral("/a-share/Big Buck Bunny"));
        QDir().mkpath(root + QStringLiteral("/b-share/Big Buck Bunny"));
        QVERIFY(QFile::copy(src + QStringLiteral("/one.bin"), root + QStringLiteral("/a-share/Big Buck Bunny/one.bin")));
        QVERIFY(QFile::copy(src + QStringLiteral("/two.bin"), root + QStringLiteral("/b-share/Big Buck Bunny/two.bin")));

        Node a(root + QStringLiteral("/a"), true), b(root + QStringLiteral("/b"), true);
        a.create();
        b.create();
        QVERIFY(a.start() && b.start());
        a.ctl->setRateLimits(0, 300 * 1024);
        b.ctl->setRateLimits(0, 120 * 1024);   // what A gets from B: well below what A sends
        UploadTracker tracker(&m_settings);
        tracker.attach(a.plugin.get());
        TransferModel ups(nullptr, true);
        connect(&tracker, &UploadTracker::uploadAdded, &ups, &TransferModel::addTransfer);
        connect(&tracker, &UploadTracker::uploadChanged, &ups, &TransferModel::updateTransfer);
        connect(&tracker, &UploadTracker::uploadRemoved, &ups, &TransferModel::removeTransfer);
        QString err;
        QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/a-share"), false, {}, &err), id);
        QCOMPARE(b.be->addTorrent(QString(), tor, root + QStringLiteral("/b-share"), false, {}, &err), id);
        QVERIFY(QTest::qWaitFor([&] { return a.snap(id).totalDone > 0 && b.snap(id).totalDone > 0; }, 30000));
        a.ctl->addPeer(id, b.endpoint());

        // A's row of B: A sends to B and B to A
        int topUp = 0, topDown = 0, topReceived = 0;   // the most seen in A's rows, and what A's torrent received
        auto both = [&] {
            topReceived = qMax(topReceived, a.snap(id).rateDownBps);
            for (const TransferInfo &t : tracker.uploads()) {
                topUp = qMax(topUp, t.rateUpBps);
                topDown = qMax(topDown, t.rateDownBps);
                if (t.state == TransferState::Transferring && t.rateUpBps > 0 && t.rateDownBps >= 32 * 1024) return t;
            }
            return TransferInfo();
        };
        QVERIFY2(QTest::qWaitFor([&] { return !both().id.isEmpty(); }, 40000),
                 qPrintable(QStringLiteral("no row of A sending to B and getting at least 32 KB/s from it: %1 rows, at most %2 B/s up and %3 B/s down in them while A's torrent "
                                           "received up to %4 B/s; A has %5 bytes, B %6")
                                .arg(tracker.uploads().size()).arg(topUp).arg(topDown).arg(topReceived)
                                .arg(a.snap(id).totalDone).arg(b.snap(id).totalDone)));
        const int r = ups.rowOfId(both().id);
        QVERIFY(r >= 0);
        const TransferInfo shown = ups.transferAt(r);
        QCOMPARE(shown.peer.net, Net::BitTorrent);
        qInfo("A's row of B: up %s, down %s", qPrintable(fmt::rate(shown.rateUpBps)), qPrintable(fmt::rate(shown.rateDownBps)));
        QVERIFY(shown.rateDownBps > 0 && shown.rateDownBps <= 200 * 1024);   // B's own limit
        QCOMPARE(ups.data(ups.index(r, transfers::DFileDown), Qt::DisplayRole).toString(), fmt::rate(shown.rateDownBps));
        QCOMPARE(ups.data(ups.index(r, transfers::DFileUp), Qt::DisplayRole).toString(), fmt::rate(shown.rateUpBps));

        // the file's figures beside it (what the engine gives the model), and an eD2k upload of another file
        TransferInfo ed;
        ed.id = QStringLiteral("ed2k-up-48");
        ed.isUpload = true;
        ed.name = QStringLiteral("Sample Show 01.mkv");
        ed.size = 9 * 1000 * 1000;
        ed.state = TransferState::Transferring;
        ed.statusText = ShownText::untyped(QStringLiteral("Uploading"));
        ed.rateUpBps = 2000;
        ed.networks = {Net::ED2K};
        ed.peer.net = Net::ED2K;
        ups.addTransfer(ed);
        FileTraffic file, other;
        file.size = 6 * 1024 * 1024 + 10;
        file.rateDownBps = 6 * 1000 * 1000;   // the torrent, from all its peers and networks
        file.rateUpBps = 7 * 1000 * 1000;
        file.uploadedSession = 3 * 1000 * 1000;
        file.uploadedTotal = 12 * 1000 * 1000;
        other.size = ed.size;
        other.rateDownBps = 5 * 1000 * 1000;
        other.uploadedSession = other.uploadedTotal = 1000;
        ups.setTraffic({{shown.id, file}, {ed.id, other}});
        const int rb = ups.rowOfId(shown.id), re = ups.rowOfId(ed.id);
        const TransferInfo now = ups.transferAt(rb);
        QCOMPARE(ups.data(ups.index(rb, transfers::DFileDown), Qt::DisplayRole).toString(),
                 now.rateDownBps > 0 ? fmt::rate(now.rateDownBps) : QString());
        QCOMPARE(ups.data(ups.index(rb, transfers::DSession), Qt::DisplayRole).toString(), fmt::size(file.uploadedSession));
        QCOMPARE(ups.data(ups.index(rb, transfers::DTotal), Qt::DisplayRole).toString(), fmt::size(file.uploadedTotal));
        QVERIFY(ups.data(ups.index(rb, transfers::DRatio), Qt::DisplayRole).toString().startsWith(QLatin1Char('1')));
        QCOMPARE(ups.data(ups.index(re, transfers::DFileDown), Qt::DisplayRole).toString(), fmt::rate(other.rateDownBps));
        // sorted by what is shown: the eD2k row's 5 MB/s before B's own speed (the torrent's 6 MB/s is not B's)
        ups.sort(transfers::DFileDown, Qt::DescendingOrder);
        QVERIFY2(ups.rowOfId(ed.id) < ups.rowOfId(shown.id), qPrintable(fmt::rate(ups.transferAt(ups.rowOfId(shown.id)).rateDownBps)));
        // the header's tool tip says what the column holds in the uploads list
        const QString tip = ups.headerData(transfers::DFileDown, Qt::Horizontal, Qt::ToolTipRole).toString();
        QVERIFY2(tip.contains(QStringLiteral("BitTorrent")) && tip.contains(QStringLiteral("this user")), qPrintable(tip));
        QVERIFY(TransferModel(nullptr, false).headerData(transfers::DFileDown, Qt::Horizontal, Qt::ToolTipRole).toString()
                == QStringLiteral("How fast this file is downloaded now, from all networks together"));
    }
};

int main(int argc, char **argv)
{
    preApplicationSetup();
    QApplication app(argc, argv);
    installClassicLook(&app);
    TstIss1Uploads t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_iss1_uploads.moc"

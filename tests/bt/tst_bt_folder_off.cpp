// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX [net-611] G4: BitTorrent and a folder of Shared Files whose BitTorrent is switched off (mx/folder_nets.h).
// The core leaves the files of such a folder out of the list it gives the plugin (G1); the plugin also reads the
// folders from the library (LibraryAccess::folderNets) and judges every spelling of a path by them:
//   * a finished torrent with a file in such a folder stops seeding, the whole torrent; its uploads end with the
//     reason that names the switch, the tracker hears "stopped", nothing more is sent, the other file of it says
//     why it is not seeded; switched on again it seeds again (a new leecher gets it all), the tracker hears "started"
//   * a torrent whose row is removed is not kept without its row when its files are in such a folder, also when the
//     library names that folder by a link (BtPlugin::sharedOnBitTorrent)
//   * a torrent still downloading goes on; once complete it is held as a finished one (its file never was in the
//     list), the tracker hears "stopped", and switched on it seeds
// Offline: sessions and a tracker on 127.0.0.1, DHT/LSD off. Every name is made up.
#include "bt_test_util.h"
#include "bt_plugin_impl.h"

#include "core/rate_limiter.h"
#include "mx/folder_nets.h"
#include "mx/publish_info.h"

#include <QtCore/QTimer>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>

#include <libtorrent/bencode.hpp>
#include <libtorrent/create_torrent.hpp>

using namespace bttest;

namespace {

constexpr int kPiece = 16384;

// answers every announce with no peers; notes "<port> <event>" of each (event "" = a regular announce). Its answer
// to a "completed" waits holdCompletedMs
class TestTracker : public QTcpServer {
public:
    QStringList heard;
    int holdCompletedMs = 0;
    TestTracker()
    {
        listen(QHostAddress::LocalHost);
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *s = nextPendingConnection();
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            connect(s, &QTcpSocket::readyRead, this, [this, s] {
                const QByteArray q = s->property("q").toByteArray() + s->readAll();
                s->setProperty("q", q);
                if (!q.contains("\r\n\r\n") || s->property("answered").toBool()) return;
                s->setProperty("answered", true);
                const QString line = QString::fromLatin1(q).section(QLatin1Char('\n'), 0, 0);
                auto arg = [&line](const char *k) {
                    return line.section(QStringLiteral("%1=").arg(QLatin1String(k)), 1).section(QLatin1Char('&'), 0, 0).section(QLatin1Char(' '), 0, 0);
                };
                heard << arg("port") + QLatin1Char(' ') + arg("event");
                const QByteArray body = "d8:intervali1800e5:peers0:e";
                QTimer::singleShot(arg("event") == QLatin1String("completed") ? holdCompletedMs : 0, s, [s, body] {
                    s->write("HTTP/1.0 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                    s->disconnectFromHost();
                });
            });
        });
    }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1/announce").arg(serverPort()); }
    int count(int port, const QString &event) const { return int(heard.count(QStringLiteral("%1 %2").arg(port).arg(event))); }
};

// the library as the plugin sees it: the folders switched off, nothing else is asked here
class FakeLibrary : public mx::LibraryAccess {
public:
    mx::FolderNets nets;
    QList<mx::SharedFile> sharedFiles() const override { return {}; }
    bool findByHash(const mx::FileHashes &, mx::SharedFile *) const override { return false; }
    QByteArray read(const mx::FileHashes &, qint64, qint64) override { return {}; }
    QList<QByteArray> ed2kPartHashes(const mx::FileHashes &) const override { return {}; }
    mx::FolderNets folderNets() const override { return nets; }
};

struct Made {
    QString id;
    QByteArray torrent;
    QStringList files;   // absolute, in the torrent's order
};

// a torrent of the files below save/top (names relative to it), the data written first
Made makeData(const QString &save, const QString &top, const QList<QPair<QString, qint64>> &names, const QString &tracker, quint32 seed)
{
    Made m;
    const QString root = save + QLatin1Char('/') + top;
    for (int i = 0; i < names.size(); ++i) {
        const QString p = root + QLatin1Char('/') + names.at(i).first;
        makeFile(p, names.at(i).second, seed + quint32(i));
        m.files << QFileInfo(p).absoluteFilePath();
    }
    std::sort(m.files.begin(), m.files.end());
    lt::create_torrent ct(mxtest::torrentFiles(QDir::toNativeSeparators(root).toStdString()), kPiece, lt::create_torrent::v1_only);
    if (!tracker.isEmpty())
        ct.add_tracker(tracker.toStdString(), 0);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(save).toStdString());
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    m.torrent = QByteArray(out.data(), int(out.size()));
    m.id = infoHashOf(m.torrent);
    return m;
}

mx::SharedFile shared(const QString &path)
{
    mx::SharedFile s;
    s.path = path;
    s.name = QFileInfo(path).fileName();
    s.size = QFileInfo(path).size();
    return s;
}

QList<mx::SharedFile> sharedList(const QStringList &paths)
{
    QList<mx::SharedFile> l;
    for (const QString &p : paths)
        l << shared(p);
    return l;
}

QString addSeeding(Node &n, const Made &m, const QString &save)
{
    QString err;
    const QString id = n.be->addTorrent(QString(), m.torrent, save, false, {}, &err);
    if (id != m.id)
        qWarning("add failed: %s", qPrintable(err));
    if (!QTest::qWaitFor([&] { return n.snap(m.id).finished && n.snap(m.id).hasMetadata; }, 60000))
        qWarning("not finished: %s", qPrintable(n.snap(m.id).statusText));
    return id;
}

const QString kOffReason = QStringLiteral("Stopped: its folder is switched off for this network");

int endedOff(const Node &n)
{
    int c = 0;
    for (const mx::TransferInfo &t : n.uploads)
        if (QString(t.statusText) == kOffReason)
            ++c;
    return c;
}

} // namespace

class TstBtFolderOff : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { mx::registerMetaTypes(); }
    void finishedTorrentStopsAndSaysStopped();
    void notKeptWithoutRowUnderLinkedFolder();
};

void TstBtFolderOff::finishedTorrentStopsAndSaysStopped()
{
    const QString root = freshDir(QStringLiteral("folder-off"));
    const QString save = root + QStringLiteral("/share");
    TestTracker tracker;
    QVERIFY(tracker.isListening());
    // two files in two sub folders of a shared folder: the second sub folder is switched off for BitTorrent
    const Made m = makeData(save, QStringLiteral("set"), {{QStringLiteral("kept/first-part.bin"), 3 * 1024 * 1024},
                                                          {QStringLiteral("held/second-part.bin"), 3 * 1024 * 1024}},
                            tracker.url(), 301);
    const QString offFolder = save + QStringLiteral("/set/held");
    const bool heldFirst = m.files.at(0).contains(QStringLiteral("/held/"));   // the torrent's order
    const QString keptFile = m.files.at(heldFirst ? 1 : 0), offFile = m.files.at(heldFirst ? 0 : 1);
    QVERIFY(keptFile.contains(QStringLiteral("/kept/")) && offFile.contains(QStringLiteral("/held/")));

    mx::CoreRateLimiter limiter(nullptr);   // the seed sends slowly: the download is still running at the switch
    QTimer tick;
    tick.setInterval(1000);
    connect(&tick, &QTimer::timeout, &limiter, &mx::CoreRateLimiter::tick);
    tick.start();
    limiter.setLimits(0, 200 * 1024);

    FakeLibrary lib;
    Node a(root + QStringLiteral("/a"), /*limitLan*/ true), b(root + QStringLiteral("/b"));
    a.library = &lib;
    a.limiter = &limiter;
    a.create();
    b.create();
    QVERIFY(a.start());
    QVERIFY(b.start());
    const int aPort = a.plugin->status().listenPort;
    QCOMPARE(addSeeding(a, m, save), m.id);
    a.plugin->setSharedFiles(sharedList(m.files));
    QVERIFY2(QTest::qWaitFor([&] { return tracker.count(aPort, QStringLiteral("started")) + tracker.count(aPort, QString()) > 0; }, 20000),
             qPrintable(tracker.heard.join(QLatin1Char(','))));

    QString err;
    QCOMPARE(b.be->addTorrent(QString(), m.torrent, root + QStringLiteral("/b-data"), false, {}, &err), m.id);
    b.ctl->addPeer(m.id, a.endpoint());
    QVERIFY2(QTest::qWaitFor([&] { return b.snap(m.id).totalDone > 300 * 1024 && !a.uploads.isEmpty(); }, 30000),
             qPrintable(b.snap(m.id).statusText));
    QVERIFY(!b.snap(m.id).finished);

    // ---- switched off. The core's list loses the file (G1); here the list still names it: the plugin judges by the
    // library's folders itself (the paths it gives its session)
    QVERIFY(lib.nets.set(offFolder, mx::Net::BitTorrent, false));
    const int stoppedBefore = tracker.count(aPort, QStringLiteral("stopped"));
    a.plugin->setSharedFiles(sharedList(m.files));
    QVERIFY2(QTest::qWaitFor([&] { return a.snap(m.id).paused; }, 15000), qPrintable(a.snap(m.id).statusText));
    QVERIFY2(QTest::qWaitFor([&] { return tracker.count(aPort, QStringLiteral("stopped")) > stoppedBefore; }, 15000),
             qPrintable(tracker.heard.join(QLatin1Char(','))));
    QVERIFY2(QTest::qWaitFor([&] { return endedOff(a) > 0; }, 10000), "no upload row ended with the switch's reason");
    for (const mx::TransferInfo &t : std::as_const(a.uploads))
        QVERIFY2(t.state != mx::TransferState::Transferring, qPrintable(QString(t.statusText)));
    QVERIFY2(a.snap(m.id).notSeeding.contains(QStringLiteral("switched off for BitTorrent")), qPrintable(a.snap(m.id).notSeeding));
    const mx::PublishInfo pi = a.plugin->publishInfo(shared(keptFile));
    QCOMPARE(int(pi.reason), int(mx::PublishReason::BtOtherFileFolderOff));
    QCOMPARE(pi.args.value(0).toString(), QStringLiteral("second-part.bin"));
    // nothing more is sent: the downloader stands still, the seed's total too
    QTest::qWait(1500);
    const qint64 bAt = b.snap(m.id).totalDone, aUp = a.snap(m.id).uploadedBytes;
    QTest::qWait(3000);
    QCOMPARE(b.snap(m.id).totalDone, bAt);
    QCOMPARE(a.snap(m.id).uploadedBytes, aUp);
    QVERIFY(!b.snap(m.id).finished);

    // ---- on again: it seeds, the tracker hears it, the download completes
    QVERIFY(lib.nets.set(offFolder, mx::Net::BitTorrent, true));
    const int startedBefore = tracker.count(aPort, QStringLiteral("started"));
    a.plugin->setSharedFiles(sharedList(m.files));
    QVERIFY2(QTest::qWaitFor([&] { return !a.snap(m.id).paused; }, 15000), qPrintable(a.snap(m.id).statusText));
    QVERIFY2(QTest::qWaitFor([&] { return tracker.count(aPort, QStringLiteral("started")) > startedBefore; }, 15000),
             qPrintable(tracker.heard.join(QLatin1Char(','))));
    limiter.setLimits(0, 1024 * 1024);   // about 6 s for the new leecher: it is looked at while it downloads
    // a fresh leecher gets it all (the old one waits before it tries a peer again that left it: libtorrent's rule, as
    // after the user's Pause and Resume, tst_engine_seedpause)
    // ... and its download goes on although its own folder is switched off for BitTorrent there: the switch does not
    // touch a running download
    tracker.holdCompletedMs = 3000;
    FakeLibrary libC;
    QVERIFY(libC.nets.set(root + QStringLiteral("/c-data"), mx::Net::BitTorrent, false));
    Node c(root + QStringLiteral("/c"));
    c.library = &libC;
    c.create();
    QVERIFY(c.start());
    c.plugin->setSharedFiles({});
    QCOMPARE(c.be->addTorrent(QString(), m.torrent, root + QStringLiteral("/c-data"), false, {}, &err), m.id);
    c.ctl->addPeer(m.id, a.endpoint());
    QVERIFY(QTest::qWaitFor([&] { return c.snap(m.id).totalDone > 0; }, 30000));
    c.plugin->setSharedFiles({});   // the library pushes its list again while it runs
    QTest::qWait(2000);             // (the session looks at it with that list while it downloads)
    QVERIFY(!c.snap(m.id).paused);
    QVERIFY(!c.snap(m.id).finished);
    QVERIFY2(QTest::qWaitFor([&] { return c.snap(m.id).finished; }, 60000),
             qPrintable(QStringLiteral("%1; the seed: %2").arg(c.snap(m.id).statusText, a.snap(m.id).statusText)));
    QCOMPARE(int(a.plugin->publishInfo(shared(keptFile)).reason) == int(mx::PublishReason::BtOtherFileFolderOff), false);
    // complete: held like a finished torrent although its files were never in the list. The tracker answers its
    // "completed" 3 s late: a torrent paused while its announce is on its way would never tell the tracker "stopped"
    // (libtorrent sends it only to a tracker that has answered), so it is paused once the answer is in
    const int cPort = c.plugin->status().listenPort;
    QVERIFY2(QTest::qWaitFor([&] { return c.snap(m.id).paused; }, 15000), qPrintable(c.snap(m.id).statusText));
    QVERIFY2(c.snap(m.id).notSeeding.contains(QStringLiteral("switched off for BitTorrent")), qPrintable(c.snap(m.id).notSeeding));
    QVERIFY2(QTest::qWaitFor([&] { return tracker.count(cPort, QStringLiteral("stopped")) > 0; }, 15000),
             qPrintable(tracker.heard.join(QLatin1Char(','))));
    QTest::qWait(1000);
    QVERIFY(c.snap(m.id).paused);
    // switched on there: it seeds
    QVERIFY(libC.nets.set(root + QStringLiteral("/c-data"), mx::Net::BitTorrent, true));
    c.plugin->setSharedFiles({});
    QVERIFY2(QTest::qWaitFor([&] { return !c.snap(m.id).paused; }, 15000), qPrintable(c.snap(m.id).statusText));
    QVERIFY(c.snap(m.id).notSeeding.isEmpty());
}

// the library names the shared folder by a link; the torrent's files are judged by their real paths
void TstBtFolderOff::notKeptWithoutRowUnderLinkedFolder()
{
#ifdef Q_OS_WIN
    QSKIP("a link to a folder needs rights on Windows");
#endif
    const QString root = freshDir(QStringLiteral("folder-off-link"));
    const QString real = root + QStringLiteral("/real");
    const Made one = makeData(real, QStringLiteral("box"), {{QStringLiteral("only-file.bin"), 200000}}, QString(), 401);
    const Made two = makeData(real, QStringLiteral("open"), {{QStringLiteral("other-file.bin"), 200000}}, QString(), 402);
    const QString link = root + QStringLiteral("/link");
    QVERIFY(QFile::link(real, link));
    const QString linkedOne = link + QStringLiteral("/box/only-file.bin"), linkedTwo = link + QStringLiteral("/open/other-file.bin");
    QVERIFY(QFileInfo::exists(linkedOne));

    FakeLibrary lib;
    Node a(root + QStringLiteral("/a"));
    a.library = &lib;
    a.create();
    QVERIFY(a.start());
    const Made three = makeData(link, QStringLiteral("box"), {{QStringLiteral("linked-file.bin"), 200000}}, QString(), 403);
    QCOMPARE(addSeeding(a, one, real), one.id);   // its files spelled as they really are
    QCOMPARE(addSeeding(a, two, real), two.id);
    QCOMPARE(addSeeding(a, three, link), three.id);   // spelled as the library spells them
    const QList<mx::SharedFile> all = sharedList({linkedOne, linkedTwo, three.files.first()});
    a.plugin->setSharedFiles(all);
    QTest::qWait(1500);
    // switched off as the library spells the folder; the list still names the files (a list that has not gone through
    // the core's gate): the folder decides, and the torrent's words name it for either spelling of its files
    QVERIFY(lib.nets.set(link + QStringLiteral("/box"), mx::Net::BitTorrent, false));
    a.plugin->setSharedFiles(all);
    for (const QString &id : {one.id, three.id})
        QVERIFY2(QTest::qWaitFor([&] { return a.snap(id).notSeeding.contains(QStringLiteral("switched off for BitTorrent")); }, 15000),
                 qPrintable(a.snap(id).notSeeding));
    QVERIFY(!a.snap(two.id).paused);
    QVERIFY(!a.be->keepWithoutRow(one.id));     // its file is not offered on BitTorrent
    QVERIFY(!a.be->keepWithoutRow(three.id));   // nor under the link's spelling
    QVERIFY(a.be->keepWithoutRow(two.id));      // the folder beside it is on
}

QTEST_MAIN(TstBtFolderOff)
#include "tst_bt_folder_off.moc"

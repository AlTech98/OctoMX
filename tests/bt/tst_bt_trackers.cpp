// SPDX-License-Identifier: GPL-3.0-or-later
// [trk-1] Edit Trackers: pasted lists, and what the user changed with a real libtorrent session and a
// small HTTP tracker on 127.0.0.1 (who is asked, what stays after a restart, what comes back).
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QSignalSpy>

#include <libtorrent/announce_entry.hpp>

#include "bt_test_util.h"
#include "bt_plugin_impl.h"   // [iss-47] torrentTrace()
#include "bt_tracker_state.h"   // [small-611] trackerOf

using namespace bttest;
using namespace mx;

namespace {
// answers every announce with no peers, 3 seeds and 2 others; notes the "k" of each
class HttpTracker : public QTcpServer {
public:
    QStringList asked;
    QByteArray body = "d8:completei3e10:incompletei2e8:intervali1800e5:peers0:e";   // [iss-51] what it answers
    HttpTracker()
    {
        listen(QHostAddress::LocalHost);
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *s = nextPendingConnection();
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            connect(s, &QTcpSocket::readyRead, this, [this, s] {
                // [flaky-1] a request can come in more than one piece: one announce is one request, noted once
                const QByteArray q = s->property("q").toByteArray() + s->readAll();
                s->setProperty("q", q);
                if (!q.contains("\r\n\r\n") || s->property("answered").toBool()) return;
                s->setProperty("answered", true);
                const QString line = QString::fromLatin1(q).section(QLatin1Char('\n'), 0, 0);
                asked << line.section(QStringLiteral("k="), 1).section(QLatin1Char('&'), 0, 0);
                s->write("HTTP/1.0 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
                s->disconnectFromHost();
            });
        });
    }
    QString url(const char *k) const { return QStringLiteral("http://127.0.0.1:%1/announce?k=%2").arg(serverPort()).arg(QLatin1String(k)); }
};

QStringList urls(const QList<Tracker> &l)
{
    QStringList out;
    for (const Tracker &t : l) out << t.url;
    out.sort();
    return out;
}
QStringList sorted(QStringList l) { l.sort(); return l; }

// [flaky-1] the first list told for `id` in `spy` (-1: none yet). torrentTrackers carries no request: an answer must be
// for this torrent, and no answer may be left on its way when the next request is made (edit() takes its own)
int toldFor(const QSignalSpy &spy, const QString &id)
{
    for (int i = 0; i < spy.size(); ++i)
        if (spy.at(i).at(0).toString() == id) return i;
    return -1;
}

TorrentTrackers ask(Node &n, const QString &id)
{
    QSignalSpy spy(n.ev, &TorrentEvents::torrentTrackers);
    // [i2p-2] a wait for the answer, not a bound: on a busy machine the worker answered after more than 10 s (behind
    // synced writes), and an empty list came back for the one just edited (a full run under load)
    if (!n.be->requestTrackers(id)) return {};
    if (!QTest::qWaitFor([&] { return toldFor(spy, id) >= 0; }, 60000)) {
        qWarning("no answer with the trackers of %s in 60 s", qPrintable(id));
        return {};
    }
    return spy.at(toldFor(spy, id)).at(1).value<TorrentTrackers>();
}

void edit(Node &n, const QString &id, const QList<Tracker> &list, bool exactly = false)
{
    const TorrentTrackers now = ask(n, id);
    // [flaky-1] the worker answers a change with the new list (what the Edit Trackers window shows next). Taken here: on
    // a busy machine it came after the next ask() had asked, and that ask() took it for its own answer (a list from
    // before that ask's change, or of another torrent: "1 tracker instead of 2", tst_bt_trackers.cpp:175 on macOS)
    QSignalSpy spy(n.ev, &TorrentEvents::torrentTrackers);
    QVERIFY(n.be->editTrackers(id, trackerEdit(now, list, exactly)));
    QVERIFY(QTest::qWaitFor([&] { return toldFor(spy, id) >= 0; }, 60000));   // [i2p-2] was 10 s, see ask()
}

QString magnet(const QString &id, const QStringList &trackers)
{
    QString m = QStringLiteral("magnet:?xt=urn:btih:") + id;
    for (const QString &t : trackers) m += QStringLiteral("&tr=") + QString::fromLatin1(QUrl::toPercentEncoding(t));
    return m;
}

QByteArray privateTorrent(const QString &file, const QString &tracker)
{
    lt::create_torrent ct(lt::list_files(QDir::toNativeSeparators(file).toStdString()), 16384, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(file).absolutePath()).toStdString());
    ct.set_priv(true);
    ct.add_tracker(tracker.toStdString(), 0);
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    return QByteArray(out.data(), int(out.size()));
}
} // namespace

class TstBtTrackers : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { registerMetaTypes(); }
    void addresses();
    void pastedLists();
    void changes();
    void editedListIsKept();
    void whatOctoMXAdds();
    void metadataArrivesLater();
    void changedBeforeItIsAdded();
    void askedWhileAddedAgain();   // [rare-604]
    void privateTorrents();
    void tracesAreKept();   // [iss-47] round 2, audit point 4
    void forceReannounceKeepsMinInterval();   // [iss-51]
    void stateOfWays_data();   // [small-611]
    void stateOfWays();
};

void TstBtTrackers::addresses()
{
    for (const char *good : {"http://tracker.example.org/announce", "https://tracker.example.org:8443/a/b?passkey=1", "udp://tracker.example.org:1337",
                             "UDP://[2001:db8::1]:80/announce", "http://b\xc3\xbc" "cher.example/announce"})
        QVERIFY2(trackerError(QString::fromUtf8(good)).isEmpty(), good);
    for (const char *bad : {"", "tracker.example.org", "ftp://tracker.example.org", "wss://tracker.example.org", "http://", "http:///announce",
                            "udp://tracker.example.org", "http://tracker.example.org:99999/announce", "http://a b.example/announce", "javascript:1"})
        QVERIFY2(!trackerError(QString::fromUtf8(bad)).isEmpty(), bad);
    QCOMPARE(trackerKey(QStringLiteral("HTTP://Tracker.example.org:80/announce/")), trackerKey(QStringLiteral("http://tracker.example.org/announce")));
    QCOMPARE(trackerKey(QStringLiteral("udp://tracker.example.org:1337")), trackerKey(QStringLiteral("udp://tracker.example.org:1337/announce")));
    QVERIFY(trackerKey(QStringLiteral("http://t.example/announce?k=1")) != trackerKey(QStringLiteral("http://t.example/announce?k=2")));
    QVERIFY(trackerKey(QStringLiteral("http://t.example/announce")) != trackerKey(QStringLiteral("https://t.example/announce")));
}

void TstBtTrackers::pastedLists()
{
    const TrackerText r = trackersFromText(QStringLiteral("\r\nudp://a.example:1\r\nudp://b.example:1\r\n\r\n\r\nhttp://c.example/announce  \r\nudp://A.example:1/announce\r\n"));
    QVERIFY(r.errors.isEmpty());
    QCOMPARE(trackersToText(r.list), QStringLiteral("udp://a.example:1\nudp://b.example:1\n\nhttp://c.example/announce"));
    QCOMPARE(r.list.last().tier, 1);
    const TrackerText bad = trackersFromText(QStringLiteral("udp://a.example:1\nnonsense\n"));
    QCOMPARE(bad.list.size(), 1);
    QCOMPARE(bad.errors.size(), 1);
    QVERIFY(bad.errors.first().startsWith(QStringLiteral("Line 2:")));
}

void TstBtTrackers::changes()
{
    const auto list = [](const char *t) { return trackersFromText(QString::fromLatin1(t)).list; };
    const auto key = [](const char *t) { return trackerKey(QString::fromLatin1(t)); };
    QCOMPARE(trackersToText(trackersAdded(list("udp://a:1\n\nudp://b:1"), list("udp://b:1\nudp://c:1"))), QStringLiteral("udp://a:1\n\nudp://b:1\n\nudp://c:1"));
    QCOMPARE(trackersToText(trackersWithout(list("udp://a:1\n\nudp://b:1"), {key("udp://a:1")})), QStringLiteral("udp://b:1"));
    QCOMPARE(trackersToText(trackersReplaced(list("udp://a:1\n\nudp://b:1"), key("udp://a:1"), QStringLiteral("udp://c:1"))), QStringLiteral("udp://c:1\n\nudp://b:1"));
    QCOMPARE(trackersToText(trackersReplaced(list("udp://a:1\n\nudp://b:1"), key("udp://a:1"), QStringLiteral("udp://b:1"))), QStringLiteral("udp://b:1"));
    // any order can be reached with single steps
    const QList<Tracker> ab = list("udp://a:1\nudp://b:1");
    const QList<Tracker> own = trackersMoved(ab, {key("udp://b:1")}, -1);
    QCOMPARE(trackersToText(own), QStringLiteral("udp://b:1\n\nudp://a:1"));
    QCOMPARE(trackersToText(trackersMoved(own, {key("udp://b:1")}, 1)), QStringLiteral("udp://b:1\nudp://a:1"));
    QCOMPARE(trackersToText(trackersMoved(own, {key("udp://b:1")}, -1)), trackersToText(own));   // it is the first
    // a change survives being stored
    TorrentTrackers now;
    now.list = list("udp://a:1\nudp://b:1");
    TrackerEdit e = trackerEdit(now, list("udp://b:1\n\nudp://c:1"));
    e = TrackerEdit::fromVariant(e.toVariant());
    QCOMPARE(trackersToText(e.apply(list("udp://a:1\nudp://b:1\nudp://found:1"))), QStringLiteral("udp://b:1\nudp://found:1\n\nudp://c:1"));
    QCOMPARE(trackersToText(trackerEdit(now, list("udp://c:1"), true).apply(list("udp://a:1\nudp://found:1"))), QStringLiteral("udp://c:1"));
    // none at all is a list too
    QVERIFY(TrackerEdit::fromVariant(trackerEdit(now, {}).toVariant()).apply(now.list).isEmpty());
}

// add, remove, tiers: who is asked; the same list after a restart, also when all are gone
void TstBtTrackers::editedListIsKept()
{
    const QString root = freshDir(QStringLiteral("trackers1"));
    makeFile(root + QStringLiteral("/src/Big Buck Bunny.bin"), 100000, 1);
    HttpTracker http;
    const QString id = infoHashOf(makeTorrent(root + QStringLiteral("/src/Big Buck Bunny.bin"), 16384));
    const QString profile = root + QStringLiteral("/p");
    QString err;
    {
        Node n(profile);
        n.create();
        QVERIFY(n.start());
        QCOMPARE(n.be->addTorrent(magnet(id, {http.url("a"), http.url("b")}), {}, root, false, {}, &err), id);
        TorrentTrackers t = ask(n, id);
        QCOMPARE(urls(t.list), sorted({http.url("a"), http.url("b")}));
        QCOMPARE(urls(t.original), urls(t.list));
        QVERIFY(!t.isPrivate);
        // [i2p-2] waits for the announce (it comes after synced writes) were 10 s; value(0): no answer is a failure, not a crash
        QTRY_VERIFY_WITH_TIMEOUT(http.asked.contains(QStringLiteral("a")) && http.asked.contains(QStringLiteral("b")), 60000);
        QTRY_COMPARE_WITH_TIMEOUT(int(ask(n, id).list.value(0).state), int(Tracker::Working), 60000);
        t = ask(n, id);
        QCOMPARE(t.list.value(0).seeds, 3);
        QCOMPARE(t.list.value(0).peers, 2);

        // only added: the others are not asked again
        http.asked.clear();
        edit(n, id, trackersAdded(t.list, {Tracker(http.url("c"))}));
        QTRY_VERIFY_WITH_TIMEOUT(http.asked.contains(QStringLiteral("c")), 60000);
        QCOMPARE(http.asked, QStringList{QStringLiteral("c")});
        // the added one first, "a" gone
        edit(n, id, {Tracker(http.url("c"), 0), Tracker(http.url("b"), 1)});
        t = ask(n, id);
        QCOMPARE(trackersToText(t.list), http.url("c") + QStringLiteral("\n\n") + http.url("b"));
        n.plugin->stop();
    }
    http.asked.clear();
    {
        Node n(profile);
        n.create();
        QVERIFY(n.start());
        TorrentTrackers t = ask(n, id);
        QCOMPARE(trackersToText(t.list), http.url("c") + QStringLiteral("\n\n") + http.url("b"));
        QCOMPARE(urls(t.original), sorted({http.url("a"), http.url("b")}));   // for Reset
        QTRY_VERIFY_WITH_TIMEOUT(http.asked.contains(QStringLiteral("c")) && http.asked.contains(QStringLiteral("b")), 60000);
        QVERIFY(!http.asked.contains(QStringLiteral("a")));
        edit(n, id, {});
        QVERIFY(ask(n, id).list.isEmpty());
        n.plugin->stop();
    }
    Node n(profile);
    n.create();
    QVERIFY(ask(n, id).list.isEmpty());
}

// bt/extraTrackers, the same torrent found again by a search, the trackers added to all torrents
void TstBtTrackers::whatOctoMXAdds()
{
    const QString root = freshDir(QStringLiteral("trackers2"));
    const QString id = QString(40, QLatin1Char('a')), id2 = QString(40, QLatin1Char('b'));
    const QString extra = QStringLiteral("udp://127.0.0.1:9/extra"), own = QStringLiteral("udp://127.0.0.1:9/own"), all = QStringLiteral("udp://127.0.0.1:9/all"),
                  found = QStringLiteral("udp://127.0.0.1:9/found"), later = QStringLiteral("udp://127.0.0.1:9/later");
    QString err;
    {
        Node n(root + QStringLiteral("/p"));
        n.create();
        n.settings.setValue(QString(keys::bt::ExtraTrackers), QStringList{extra});
        n.plugin->addServer(all, QString());
        n.destroy();
        n.create();
        n.settings.setValue(QString(keys::bt::ExtraTrackers), QStringList{extra});
        QVERIFY(n.start());
        // the settings are read again (a moment after they change): [flaky-1] waited for, not slept for
        QTRY_VERIFY_WITH_TIMEOUT(urls(n.be->trackersIn(magnet(id, {own})).list).contains(extra), 10000);
        for (const QString &t : {id, id2}) {
            QCOMPARE(n.be->addTorrent(magnet(t, {own}), {}, root, true, {}, &err), t);
            QCOMPARE(urls(ask(n, t).list), sorted({own, extra, all}));
        }
        edit(n, id, {Tracker(own)});
        edit(n, id2, {Tracker(own)}, true);
        n.be->addTorrent(magnet(id, {own, found}), {}, root, true, {}, &err);
        n.be->addTorrent(magnet(id2, {own, found}), {}, root, true, {}, &err);
        QCOMPARE(urls(ask(n, id).list), sorted({own, found}));   // a new one is welcome, the removed ones stay away
        QCOMPARE(urls(ask(n, id2).list), QStringList{own});      // exactly this list
        n.plugin->addServer(later, QString());
        QCOMPARE(urls(ask(n, id).list), sorted({own, found, later}));
        n.plugin->stop();
    }
    Node n(root + QStringLiteral("/p"));
    n.create();
    QCOMPARE(urls(ask(n, id).list), sorted({own, found, later}));
    QCOMPARE(urls(ask(n, id2).list), QStringList{own});
}

void TstBtTrackers::metadataArrivesLater()
{
    const QString root = freshDir(QStringLiteral("trackers3"));
    const QString src = root + QStringLiteral("/src/Big Buck Bunny.bin");
    makeFile(src, 300000, 3);
    const QByteArray tor = makeTorrent(src, 16384);
    const QString id = infoHashOf(tor);
    const QString one = QStringLiteral("udp://127.0.0.1:9/one"), two = QStringLiteral("udp://127.0.0.1:9/two");
    QString err;
    Node a(root + QStringLiteral("/a"));
    a.create();
    QVERIFY(a.start());
    QCOMPARE(a.be->addTorrent(QString(), tor, root + QStringLiteral("/src"), false, {}, &err), id);
    {
        Node b(root + QStringLiteral("/b"));
        b.create();
        QVERIFY(b.start());
        QCOMPARE(b.be->addTorrent(magnet(id, {one}), {}, root + QStringLiteral("/dl"), false, {}, &err), id);
        edit(b, id, {Tracker(two)});
        b.ctl->addPeer(id, a.endpoint());
        QTRY_VERIFY_WITH_TIMEOUT(b.snap(id).hasMetadata, 30000);
        QCOMPARE(urls(ask(b, id).list), QStringList{two});
        b.be->addTorrent(QString(), tor, root + QStringLiteral("/dl"), false, {}, &err);   // the .torrent file too
        b.plugin->stop();
    }
    Node b(root + QStringLiteral("/b"));
    b.create();
    const TorrentTrackers t = ask(b, id);
    QCOMPARE(urls(t.list), QStringList{two});
    QCOMPARE(urls(t.original), QStringList{one});
}

// what "Restart Download" does: the change is there before the torrent, a removed tracker is never asked
void TstBtTrackers::changedBeforeItIsAdded()
{
    const QString root = freshDir(QStringLiteral("trackers4"));
    HttpTracker http;
    const QString id = QString(40, QLatin1Char('c'));
    QString err;
    Node n(root + QStringLiteral("/p"));
    n.create();
    QVERIFY(n.start());
    const QString link = magnet(id, {http.url("a"), http.url("b")});
    TorrentTrackers t = n.be->trackersIn(link);
    QCOMPARE(urls(t.list), sorted({http.url("a"), http.url("b")}));
    QVERIFY(!n.be->requestTrackers(id));
    QVERIFY(n.be->editTrackers(id, trackerEdit(t, {Tracker(http.url("b"))})));
    QCOMPARE(n.be->addTorrent(link, {}, root, false, {}, &err), id);
    QTRY_VERIFY_WITH_TIMEOUT(http.asked.contains(QStringLiteral("b")), 10000);
    QTest::qWait(500);
    QVERIFY(!http.asked.contains(QStringLiteral("a")));
    QCOMPARE(urls(ask(n, id).list), QStringList{http.url("b")});
}

// [rare-604] what Restart Download does in the Edit Trackers window: asked before libtorrent has the torrent, then it
// leaves and is added again (the same id) before it ever was in the session. The question was kept with the torrent
// that left and went with it: the window showed "loading" for good. It is answered once the torrent is in the session
void TstBtTrackers::askedWhileAddedAgain()
{
    const QString root = freshDir(QStringLiteral("trackers-again"));
    const QString id = QString(40, QLatin1Char('d'));
    const QString one = QStringLiteral("udp://127.0.0.1:9/one");
    QString err;
    Node n(root + QStringLiteral("/p"));
    n.create();
    QVERIFY(n.start());
    QSignalSpy spy(n.ev, &TorrentEvents::torrentTrackers);
    QSignalSpy added(n.ev, &TorrentEvents::torrentAdded);
    QCOMPARE(n.be->addTorrent(magnet(id, {one}), {}, root, false, {}, &err), id);
    QVERIFY(n.be->requestTrackers(id));   // the worker has not added it to libtorrent yet: the question waits
    n.be->removeTorrent(id, false);
    QCOMPARE(n.be->addTorrent(magnet(id, {one}), {}, root, false, {}, &err), id);
    QVERIFY(QTest::qWaitFor([&] { return !added.isEmpty(); }, 60000));   // in the session (synced writes before it)
    QVERIFY2(QTest::qWaitFor([&] { return toldFor(spy, id) >= 0; }, 10000), "the question asked before the torrent was added again got no answer");
    QCOMPARE(urls(spy.at(toldFor(spy, id)).at(1).value<TorrentTrackers>().list), QStringList{one});
}

void TstBtTrackers::privateTorrents()
{
    const QString root = freshDir(QStringLiteral("trackers5"));
    const QString src = root + QStringLiteral("/src/Big Buck Bunny.bin");
    makeFile(src, 100000, 5);
    const QString members = QStringLiteral("udp://127.0.0.1:9/members");
    const QByteArray tor = privateTorrent(src, members);
    const QString id = infoHashOf(tor);
    QFile f(root + QStringLiteral("/private.torrent"));
    QVERIFY(f.open(QIODevice::WriteOnly) && f.write(tor) == tor.size());
    f.close();
    QString err;
    Node n(root + QStringLiteral("/p"));
    n.create();
    QVERIFY(n.start());
    QVERIFY(n.be->trackersIn(f.fileName()).isPrivate);
    QCOMPARE(n.be->addTorrent(f.fileName(), {}, root + QStringLiteral("/src"), true, {}, &err), id);
    const TorrentTrackers t = ask(n, id);
    QVERIFY(t.isPrivate);
    QCOMPARE(urls(t.original), QStringList{members});
    QCOMPARE(foreignTrackerHosts(t, {Tracker(members), Tracker(QStringLiteral("udp://open.example:1"))}), QStringList{QStringLiteral("open.example")});
    // a search finds the same torrent with public trackers: they are not added
    n.be->addTorrent(magnet(id, {QStringLiteral("udp://127.0.0.1:9/public")}), {}, root, true, {}, &err);
    QCOMPARE(urls(ask(n, id).list), QStringList{members});
}

// [iss-51] Force Reannounce (Transfers): the DHT and every tracker now, but not a tracker before the minimum interval it
// asked for is over (as libtorrent's own reannounce: a tracker that is asked sooner may refuse or ban the client). What
// was done comes back: trackers asked now, trackers asked later and in how long, the DHT.
void TstBtTrackers::forceReannounceKeepsMinInterval()
{
    const QString root = freshDir(QStringLiteral("reannounce"));
    const QString file = root + QStringLiteral("/a/files/Sample Show 04.mkv");
    makeFile(file, 300000, 48);
    HttpTracker strict, plain;
    strict.body = "d8:completei3e10:incompletei2e8:intervali1800e12:min intervali600e5:peers0:e";
    plain.body = "d8:completei3e10:incompletei2e8:intervali1800e12:min intervali1e5:peers0:e";
    lt::create_torrent ct(lt::list_files(QDir::toNativeSeparators(file).toStdString()), 16384, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(file).absolutePath()).toStdString());
    ct.add_tracker(strict.url("s").toStdString(), 0);
    ct.add_tracker(plain.url("p").toStdString(), 1);
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    const QByteArray torrent(out.data(), int(out.size()));
    Node a(root + QStringLiteral("/a"));
    a.create();
    a.settings.setValue(QString(mx::keys::bt::AnnounceToAllTrackers), true);   // both trackers are asked
    QVERIFY(a.start());
    QString err;
    const QString id = a.be->addTorrent(QString(), torrent, QFileInfo(file).absolutePath(), false, {}, &err);
    QVERIFY2(!id.isEmpty(), qPrintable(err));
    QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));
    QVERIFY2(QTest::qWaitFor([&] { return !strict.asked.isEmpty() && !plain.asked.isEmpty(); }, 30000), "the trackers were not asked");
    QTest::qWait(2000);   // past the plain tracker's minimum interval of 1 s
    const int strictBefore = int(strict.asked.size()), plainBefore = int(plain.asked.size());
    auto *announcer = dynamic_cast<mx::TorrentAnnouncer *>(a.plugin.get());
    QVERIFY(announcer);
    bool told = false;
    mx::AnnounceResult r;
    QVERIFY(announcer->announceNow(id, [&](const mx::AnnounceResult &x) { r = x; told = true; }));
    QVERIFY(QTest::qWaitFor([&] { return told; }, 20000));
    qInfo("force reannounce: %d tracker(s) now, %d later (in %lld s), DHT %s", r.trackersNow, r.trackersLater,
          static_cast<long long>(r.laterMs / 1000), r.dht ? "yes" : "no");
    QVERIFY(r.found && !r.paused);
    QCOMPARE(r.trackersNow, 1);
    QCOMPARE(r.trackersLater, 1);
    QVERIFY2(r.laterMs > 500 * 1000 && r.laterMs <= 600 * 1000, qPrintable(QString::number(r.laterMs)));
    QVERIFY2(QTest::qWaitFor([&] { return plain.asked.size() > plainBefore; }, 20000), "the tracker whose minimum interval was over was not asked");
    QTest::qWait(3000);
    QCOMPARE(int(strict.asked.size()), strictBefore);   // the strict one waits for its minimum interval
    QVERIFY(!r.dht);   // the DHT is off in these nodes

    // an unknown torrent: not this backend's
    QVERIFY(!announcer->announceNow(QStringLiteral("00112233445566778899aabbccddeeff00112233"), [](const mx::AnnounceResult &) {}));
}

// [small-611] the row of a tracker from its ways (one per listen socket: IPv4, IPv6, ...). Each letter is one way:
// W works, A is being asked, U not asked yet, F failed (the tracker answered with an error or could not be reached),
// S skipped by libtorrent (its socket cannot reach the tracker: "skipping tracker announce (unreachable)").
// A skipped way does not win over one that is not asked yet or is being asked; only when every way failed or was
// skipped the row says "failed", with a real failure's message before the skip's. A v1 torrent's v2 halves are
// never asked and do not count.
void TstBtTrackers::stateOfWays_data()
{
    QTest::addColumn<QString>("ways");
    QTest::addColumn<bool>("v2");          // the torrent has a v2 info hash too (both halves are filled then)
    QTest::addColumn<int>("state");
    QTest::addColumn<QString>("message");  // a part of the message the row shows ("" = none)
    const int unk = Tracker::Unknown, wai = Tracker::Waiting, wor = Tracker::Working, fai = Tracker::Failed;
    QTest::newRow("skipped, other not asked yet") << "SU" << false << unk << "";
    QTest::newRow("not asked yet, skipped") << "US" << false << unk << "";
    QTest::newRow("skipped, other being asked") << "SA" << false << wai << "";
    QTest::newRow("being asked, skipped") << "AS" << false << wai << "";
    QTest::newRow("skipped, other works") << "SW" << false << wor << "";
    QTest::newRow("works, skipped") << "WS" << false << wor << "";
    QTest::newRow("only skipped") << "S" << false << fai << "unreachable";
    QTest::newRow("every way skipped") << "SS" << false << fai << "unreachable";
    QTest::newRow("skipped and failed") << "SF" << false << fai << "Sample tracker refused";
    QTest::newRow("failed and skipped") << "FS" << false << fai << "Sample tracker refused";
    QTest::newRow("failed, other not asked yet") << "FU" << false << fai << "Sample tracker refused";
    QTest::newRow("failed, other being asked") << "FA" << false << wai << "";
    QTest::newRow("failed, other works") << "FW" << false << wor << "";
    QTest::newRow("nothing asked yet") << "UU" << false << unk << "";
    QTest::newRow("no way yet") << "" << false << unk << "";
    QTest::newRow("v2 torrent: skipped, other not asked yet") << "SU" << true << unk << "";
    QTest::newRow("v2 torrent: only skipped") << "S" << true << fai << "unreachable";
}

void TstBtTrackers::stateOfWays()
{
    QFETCH(QString, ways);
    QFETCH(bool, v2);
    QFETCH(int, state);
    QFETCH(QString, message);
    lt::announce_entry ae(std::string("http://tracker.example.org/announce"));
    for (const QChar c : ways) {
        lt::announce_endpoint ep;
        for (const lt::protocol_version v : {lt::protocol_version::V1, lt::protocol_version::V2}) {
            if (v == lt::protocol_version::V2 && !v2) continue;   // as libtorrent leaves it for a v1 torrent: as made
            lt::announce_infohash &ih = ep.info_hashes[v];
            switch (c.toLatin1()) {
            case 'W': ih.start_sent = true; break;
            case 'A': ih.updating = true; break;
            case 'F': ih.fails = 1; ih.message = "Sample tracker refused the announce"; break;
            case 'S': ih.fails = 1; ih.last_error = lt::errors::announce_skipped; break;
            default: break;   // U
            }
        }
        ae.endpoints.push_back(ep);
    }
    lt::info_hash_t hashes(lt::sha1_hash("0123456789abcdefghij"));
    if (v2) hashes.v2 = lt::sha256_hash("0123456789abcdefghij0123456789ab");
    const Tracker t = bt::trackerOf(ae, hashes);
    QCOMPARE(int(t.state), state);
    if (message.isEmpty()) QVERIFY2(t.message.isEmpty(), qUtf8Printable(t.message));
    else QVERIFY2(t.message.contains(message), qUtf8Printable(t.message));
    QCOMPARE(t.url, QStringLiteral("http://tracker.example.org/announce"));
}

QTEST_GUILESS_MAIN(TstBtTrackers)

// [iss-47] round 2, audit point 4: what proves that a torrent is announced and reached is kept per torrent and saved with
// it: the last tracker answer and error, the connections from and to others with the first and last one from others,
// and the last time it sent file data
void TstBtTrackers::tracesAreKept()
{
    const QString root = freshDir(QStringLiteral("traces"));
    const QString file = root + QStringLiteral("/a/files/Sample Show 03.mkv");
    makeFile(file, 600000, 47);
    HttpTracker good;
    QTcpServer closed;   // a port nothing answers on: refused
    QVERIFY(closed.listen(QHostAddress::LocalHost));
    const QString bad = QStringLiteral("http://127.0.0.1:%1/announce").arg(closed.serverPort());
    closed.close();
    lt::create_torrent ct(lt::list_files(QDir::toNativeSeparators(file).toStdString()), 16384, lt::create_torrent::v1_only);
    lt::set_piece_hashes(ct, QDir::toNativeSeparators(QFileInfo(file).absolutePath()).toStdString());
    ct.add_tracker(good.url("t").toStdString(), 0);
    ct.add_tracker(bad.toStdString(), 1);
    std::vector<char> out;
    lt::bencode(std::back_inserter(out), ct.generate());
    const QByteArray torrent(out.data(), int(out.size()));
    auto traceOf = [](const Node &n, const QString &id) { return static_cast<const mx::bt::BtPlugin *>(n.plugin.get())->torrentTrace(id); };
    QString err, id;
    mx::TorrentTrace before;
    {
        Node a(root + QStringLiteral("/a")), b(root + QStringLiteral("/b"));
        a.create();
        b.create();
        QVERIFY(a.start() && b.start());
        id = a.be->addTorrent(QString(), torrent, QFileInfo(file).absolutePath(), false, {}, &err);
        QVERIFY2(!id.isEmpty(), qPrintable(err));
        QVERIFY(QTest::qWaitFor([&] { return a.snap(id).finished; }, 30000));
        QVERIFY2(QTest::qWaitFor([&] { return traceOf(a, id).trackerOkMs > 0 && traceOf(a, id).trackerErrorMs > 0; }, 30000),
                 qPrintable(traceOf(a, id).trackerError));
        QVERIFY(!traceOf(a, id).trackerError.isEmpty());
        QVERIFY(!traceOf(a, id).trackerError.contains(QStringLiteral("127.0.0.1")));   // no address
        QCOMPARE(traceOf(a, id).incoming, qint64(0));
        const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(b.be->addTorrent(QString(), torrent, root + QStringLiteral("/b/files"), false, {}, &err) == id);
        b.ctl->addPeer(id, a.endpoint());
        QVERIFY(QTest::qWaitFor([&] { return b.snap(id).finished; }, 30000));
        QVERIFY(QTest::qWaitFor([&] { return traceOf(a, id).lastUploadMs > 0 && traceOf(b, id).outgoing > 0; }, 10000));
        before = traceOf(a, id);
        QVERIFY(before.incoming >= 1);
        QVERIFY(before.firstIncomingMs >= t0 && before.lastIncomingMs >= before.firstIncomingMs);
        QVERIFY(before.lastUploadMs >= t0);
        QCOMPARE(traceOf(b, id).incoming, qint64(0));
        QVERIFY(traceOf(b, id).lastUploadMs == 0 || traceOf(b, id).lastUploadMs >= t0);
        a.plugin->stop();
    }
    Node a(root + QStringLiteral("/a"));   // saved with the torrent
    a.create();
    QVERIFY(QTest::qWaitFor([&] { return traceOf(a, id).incoming > 0; }, 10000));
    const mx::TorrentTrace after = traceOf(a, id);
    QCOMPARE(after.incoming, before.incoming);
    QCOMPARE(after.firstIncomingMs, before.firstIncomingMs);
    QCOMPARE(after.lastIncomingMs, before.lastIncomingMs);
    QCOMPARE(after.lastUploadMs, before.lastUploadMs);
    QCOMPARE(after.trackerOkMs, before.trackerOkMs);
    QCOMPARE(after.trackerErrorMs, before.trackerErrorMs);
    QCOMPARE(after.trackerError, before.trackerError);
}

#include "tst_bt_trackers.moc"

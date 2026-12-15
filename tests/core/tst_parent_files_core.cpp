// SPDX-License-Identifier: GPL-3.0-or-later
// [parent-files] the core's file list of any torrent (SearchService::fetchTorrentFiles, core/torrent_file_lists.h):
// what is known answers at once; Rats and the cheap BitTorrent way first, the swarm a moment later (at once when no
// cheap source is there or the cheap way failed); the answer of another torrent is never taken; BitTorrent switched
// off is said; Cancel tells the plugin; no answer ends in a reason; a list that arrives teaches the search rows (the
// mark "BT (in torrent)" and the tool tip follow, tests/ui/tst_parent_files.cpp shows them).
#include <QtTest/QSignalSpy>
#include <QtTest/QtTest>

#include "core/network_manager.h"
#include "core/search_manager.h"
#include "core/torrent_file_lists.h"
#include "fake_plugin.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

using namespace mx;
using namespace mx::test;

namespace {
constexpr qint64 MB = 1024 * 1024;
QByteArray h(char c, int n) { return QByteArray(n, c); }

// the BitTorrent plugin as the core sees it: records the asks, answers as told
class FakeBt : public FakePlugin {
    Q_OBJECT
public:
    FakeBt() : FakePlugin(Net::BitTorrent, NetworkPlugin::CanSearch) {}
    QList<TorrentFilesAsk> asks;
    QList<quint32> cancels;
    QList<BundleFile> swarmFiles;     // the swarm's answer (empty: none)
    QString cheapFailure;             // the .torrent address fails with this
    QByteArray answerId;              // the id the answer names (empty: the asked one)
    void requestTorrentFiles(const TorrentFilesAsk &ask) override
    {
        asks << ask;
        FileHashes id;
        id.btih = answerId.isEmpty() ? ask.id() : answerId;
        if (!ask.swarm && !cheapFailure.isEmpty())
            QTimer::singleShot(0, this, [this, t = ask.token, id] { emit torrentFilesAnswer(t, id, QString(), {}, cheapFailure); });
        if (ask.swarm && !swarmFiles.isEmpty())
            QTimer::singleShot(50, this, [this, t = ask.token, id] { emit torrentFilesAnswer(t, id, QStringLiteral("Big Buck Bunny"), swarmFiles, QString()); });
    }
    void cancelTorrentFiles(quint32 token) override { cancels << token; }
};

QList<BundleFile> twoFiles()
{
    return {BundleFile{QStringLiteral("Big Buck Bunny/Big Buck Bunny.mkv"), 500 * MB, 0},
            BundleFile{QStringLiteral("Big Buck Bunny/poster.jpg"), 2 * MB, 1}};
}
} // namespace

class TstParentFilesCore : public QObject {
    Q_OBJECT
    struct Rig {
        SimpleSettings settings;
        FakeBt *bt = new FakeBt;
        FakePlugin *rats = new FakePlugin(Net::Rats, NetworkPlugin::CanSearch);
        std::unique_ptr<NetworkManager> net;
        std::unique_ptr<SearchManager> sm;
        explicit Rig(bool withRats = true, bool btOn = true)
        {
            QList<NetworkPlugin *> plugins{bt};
            if (withRats) plugins << rats;
            else delete rats;
            net.reset(new NetworkManager(&settings, plugins));
            net->initPlugins(QString(), nullptr, nullptr);
            if (!btOn) net->setEnabled(Net::BitTorrent, false);
            net->connectAll();
            sm.reset(new SearchManager(&settings, net.get(), nullptr));
            sm->setFlushInterval(10);
            sm->torrentFilesFetcher()->setTimes(300, 1500, 3000);
        }
    };
    static TorrentFilesAsk ask(char c)
    {
        TorrentFilesAsk a;
        a.hashes.btih = h(c, 20);
        a.name = QStringLiteral("Big Buck Bunny");
        a.links << QStringLiteral("magnet:?xt=urn:btih:%1&tr=udp%3A%2F%2Ftracker.example%3A6969").arg(QString::fromLatin1(h(c, 20).toHex()));
        return a;
    }

private slots:
    // Rats answers within the cheap time: the swarm is never asked
    void ratsFirstSwarmNotAsked()
    {
        Rig r;
        r.rats->bundleAnswers.insert(h('a', 20), twoFiles());
        QSignalSpy ready(r.sm.get(), &SearchService::torrentFilesReady);
        QSignalSpy progress(r.sm.get(), &SearchService::torrentFilesProgress);
        const quint32 t = r.sm->fetchTorrentFiles(ask('a'));
        QVERIFY(t);
        QVERIFY(ready.wait(2000));
        QCOMPARE(ready.first().at(0).toUInt(), t);
        QCOMPARE(ready.first().at(2).value<QList<BundleFile>>().size(), 2);
        QCOMPARE(r.rats->bundleRequests.size(), 1);
        QTest::qWait(500);
        for (const TorrentFilesAsk &a : r.bt->asks) QVERIFY2(!a.swarm, "the swarm was asked although Rats answered");
        QVERIFY(progress.count() >= 1);
        QVERIFY(progress.first().at(1).toStringList().contains(QStringLiteral("Rats users who know this torrent")));
        // known now: a second ask answers at once, nobody is asked
        const int asked = int(r.rats->bundleRequests.size() + r.bt->asks.size());
        QSignalSpy ready2(r.sm.get(), &SearchService::torrentFilesReady);
        r.sm->fetchTorrentFiles(ask('a'));
        QVERIFY(ready2.wait(500));
        QCOMPARE(int(r.rats->bundleRequests.size() + r.bt->asks.size()), asked);
    }

    // nobody cheap answers: the swarm after the delay, its answer wins; the links of the sources go along
    void swarmAfterTheCheapOnes()
    {
        Rig r;
        r.bt->swarmFiles = twoFiles();
        QSignalSpy ready(r.sm.get(), &SearchService::torrentFilesReady);
        QSignalSpy progress(r.sm.get(), &SearchService::torrentFilesProgress);
        QElapsedTimer clock;
        clock.start();
        const quint32 t = r.sm->fetchTorrentFiles(ask('b'));
        QVERIFY(ready.wait(3000));
        QCOMPARE(ready.first().at(0).toUInt(), t);
        QVERIFY(clock.elapsed() >= 250);   // the swarm only after the cheap ones had their moment
        QCOMPARE(r.bt->asks.size(), 2);
        QVERIFY(!r.bt->asks.at(0).swarm);
        QVERIFY(r.bt->asks.at(1).swarm);
        QCOMPARE(r.bt->asks.at(1).links, ask('b').links);
        bool swarmLine = false;
        for (const QList<QVariant> &p : progress)
            swarmLine = swarmLine || p.at(1).toStringList().contains(
                                         QStringLiteral("The BitTorrent swarm: DHT, trackers and peers (this can take a minute or two)"));
        QVERIFY(swarmLine);
        // the list is learned: known from now on
        QCOMPARE(r.sm->knownTorrentFiles(h('b', 20)).size(), 2);
    }

    // no cheap source at all (no Rats, no .torrent address): the swarm at once
    void swarmAtOnceWithoutCheapSource()
    {
        Rig r(false);
        r.bt->swarmFiles = twoFiles();
        QSignalSpy ready(r.sm.get(), &SearchService::torrentFilesReady);
        QElapsedTimer clock;
        clock.start();
        r.sm->fetchTorrentFiles(ask('c'));
        QVERIFY(ready.wait(3000));
        QVERIFY2(clock.elapsed() < 250, qPrintable(QString::number(clock.elapsed())));
    }

    // the cheap BitTorrent way fails (the .torrent address): the swarm at once, not after the delay
    void cheapFailureAsksTheSwarm()
    {
        Rig r;
        r.bt->cheapFailure = QStringLiteral("The .torrent file could not be fetched: not a .torrent file");
        r.bt->swarmFiles = twoFiles();
        r.sm->torrentFilesFetcher()->setTimes(2000, 3000, 5000);
        TorrentFilesAsk a = ask('d');
        a.torrentUrls << QStringLiteral("https://index.example/d.torrent");
        QSignalSpy ready(r.sm.get(), &SearchService::torrentFilesReady);
        QElapsedTimer clock;
        clock.start();
        r.sm->fetchTorrentFiles(a);
        QVERIFY(ready.wait(1500));
        QVERIFY(clock.elapsed() < 1000);
    }

    // an answer for another torrent is never taken
    void anotherTorrentDropped()
    {
        Rig r(false);
        r.bt->swarmFiles = twoFiles();
        r.bt->answerId = h('z', 20);
        r.sm->torrentFilesFetcher()->setTimes(0, 600, 800);
        QSignalSpy ready(r.sm.get(), &SearchService::torrentFilesReady);
        QSignalSpy failed(r.sm.get(), &SearchService::torrentFilesFailed);
        r.sm->fetchTorrentFiles(ask('e'));
        QVERIFY(failed.wait(3000));
        QCOMPARE(ready.count(), 0);
        QVERIFY(r.sm->knownTorrentFiles(h('z', 20)).isEmpty());
    }

    // a search row of a web index names some of the torrent's files, without their numbers: that is not its file list
    void partListNotKnown()
    {
        Rig r(false);
        r.bt->swarmFiles = twoFiles();
        SearchQuery q;
        q.text = QStringLiteral("bunny");
        const quint32 id = r.sm->startSearch(q);
        QVERIFY(id);
        QTRY_VERIFY(!r.bt->searches.isEmpty());
        SearchHit hit;
        hit.fileName = QStringLiteral("Big Buck Bunny");
        hit.size = 502 * MB;
        hit.isBundle = true;
        hit.hashes.btih = h('p', 20);
        hit.files = {BundleFile{QStringLiteral("poster.jpg"), 2 * MB, -1}, BundleFile{QStringLiteral("Big Buck Bunny.mkv"), 500 * MB, -1}};
        SearchSource s;
        s.net = Net::BitTorrent;
        s.uri = QStringLiteral("magnet:?xt=urn:btih:%1").arg(QString::fromLatin1(hit.hashes.btih.toHex()));
        hit.sources << s;
        hit.networks << Net::BitTorrent;
        r.bt->emitHits(r.bt->searches.last().id, {hit});
        QTRY_COMPARE(r.sm->hits(id).size(), 1);
        QCOMPARE(r.sm->hits(id).first().files.size(), 2);
        QVERIFY(r.sm->knownTorrentFiles(hit.hashes.btih).isEmpty());
        QSignalSpy ready(r.sm.get(), &SearchService::torrentFilesReady);
        r.sm->fetchTorrentFiles(ask('p'));
        QVERIFY(ready.wait(3000));
        const auto got = ready.first().at(2).value<QList<BundleFile>>();
        QVERIFY(wholeFileList(got));
        QCOMPARE(got.size(), 2);
    }

    // BitTorrent switched off: said in the lines and in the reason
    void bitTorrentOff()
    {
        Rig r(true, false);
        QSignalSpy progress(r.sm.get(), &SearchService::torrentFilesProgress);
        QSignalSpy failed(r.sm.get(), &SearchService::torrentFilesFailed);
        r.sm->fetchTorrentFiles(ask('f'));
        QVERIFY(failed.wait(4000));
        QVERIFY(r.bt->asks.isEmpty());
        QVERIFY(progress.count() >= 1);
        QVERIFY(progress.first().at(1).toStringList().contains(QStringLiteral("BitTorrent is switched off, so the swarm is not asked.")));
        QCOMPARE(failed.first().at(1).toString(), QStringLiteral("BitTorrent is switched off, so the swarm is not asked."));
    }

    // "Only over I2P" for new torrents: the swarm line says I2P (the plugin runs it in the I2P session, tst_bt_parent)
    void onlyOverI2pLine()
    {
        Rig r(false);
        r.settings.setValue(QString(keys::i2p::TorrentMode), QStringLiteral("only"));
        QSignalSpy progress(r.sm.get(), &SearchService::torrentFilesProgress);
        const quint32 t = r.sm->fetchTorrentFiles(ask('g'));
        QVERIFY(QTest::qWaitFor([&] { return !r.bt->asks.isEmpty() && r.bt->asks.last().swarm; }, 2000));
        bool line = false;
        for (const QList<QVariant> &p : progress)
            line = line || p.at(1).toStringList().contains(
                               QStringLiteral("The BitTorrent swarm over I2P: I2P trackers and peers (this can take a minute or two)"));
        QVERIFY(line);
        r.sm->cancelTorrentFiles(t);
    }

    // Cancel tells the plugin and nothing answers afterwards; no answer at all ends with a reason
    void cancelAndNoAnswer()
    {
        Rig r;
        QSignalSpy ready(r.sm.get(), &SearchService::torrentFilesReady);
        QSignalSpy failed(r.sm.get(), &SearchService::torrentFilesFailed);
        const quint32 t = r.sm->fetchTorrentFiles(ask('h'));
        QTest::qWait(400);
        r.sm->cancelTorrentFiles(t);
        QVERIFY(r.bt->cancels.contains(t));
        QCOMPARE(r.sm->torrentFilesFetcher()->running(), 0);
        QTest::qWait(300);
        QCOMPARE(failed.count() + ready.count(), 0);
        const quint32 t2 = r.sm->fetchTorrentFiles(ask('i'));
        QVERIFY(failed.wait(5000));
        QCOMPARE(failed.first().at(0).toUInt(), t2);
        QCOMPARE(failed.first().at(1).toString(), QStringLiteral("Nobody answered in time."));
    }

    // a list that arrives teaches the rows of the searches: the plain file of another network gets the torrent as its
    // source "inside" it (the Network column then says BT (in torrent), the tool tip names the torrent)
    void listTeachesTheRows()
    {
        SimpleSettings settings;
        auto *ed2k = new FakePlugin(Net::ED2K, NetworkPlugin::CanSearch);
        auto *web = new FakePlugin(Net::Web, NetworkPlugin::CanSearch);
        auto *bt = new FakeBt;
        FileHashes e;
        e.ed2k = h('1', 16);
        ed2k->cannedHits << FakePlugin::makeHit(QStringLiteral("Big Buck Bunny.mkv"), 500 * MB, e, Net::ED2K, QStringLiteral("someone"));
        FileHashes t;
        t.btih = h('j', 20);
        SearchHit tor = FakePlugin::makeHit(QStringLiteral("Big Buck Bunny 1080p"), 502 * MB, t, Net::Web);
        tor.sources.first().uri = QStringLiteral("magnet:?xt=urn:btih:%1").arg(QString::fromLatin1(h('j', 20).toHex()));
        web->cannedHits << tor;
        bt->swarmFiles = twoFiles();
        NetworkManager net(&settings, {ed2k, web, bt});
        net.initPlugins(QString(), nullptr, nullptr);
        net.connectAll();
        SearchManager sm(&settings, &net, nullptr);
        sm.setFlushInterval(10);
        sm.torrentFilesFetcher()->setTimes(0, 1000, 2000);
        QSignalSpy done(&sm, &SearchService::searchFinished);
        SearchQuery q;
        q.text = QStringLiteral("big buck bunny");
        const quint32 id = sm.startSearch(q);
        QVERIFY(done.wait(3000));
        auto inside = [&] {
            for (const SearchHit &x : sm.hits(id))
                if (x.hashes.ed2k == e.ed2k)
                    for (const SearchSource &s : x.sources)
                        if (s.extra.contains(QStringLiteral("innerOf"))) return true;
            return false;
        };
        QVERIFY(!inside());
        TorrentFilesAsk a;
        a.hashes.btih = h('j', 20);
        QSignalSpy ready(&sm, &SearchService::torrentFilesReady);
        sm.fetchTorrentFiles(a);
        QVERIFY(ready.wait(3000));
        QTRY_VERIFY_WITH_TIMEOUT(inside(), 2000);
    }
};

QTEST_MAIN(TstParentFilesCore)
#include "tst_parent_files_core.moc"

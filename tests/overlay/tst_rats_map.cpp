// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the Rats network from the real plugin (src/net/overlay/rats_map.cpp): real librats links over
// 127.0.0.1 to small fake rats-search peers. Who is linked, who brought what for a search and when, what a claim may do,
// and that reading the map sends nothing.
#include <QtTest/QtTest>

#include <memory>

#include "mx/maps/rats_map.h"
#include "ovl_test_support.h"
#include "rats_search_plugin.h"

using namespace mx::ovl;
using namespace ovltest;
namespace rm = mx::ratsmap;

namespace {

QJsonObject torrent(int i, const QString &name)
{
    return {{QStringLiteral("hash"), QStringLiteral("%1").arg(i, 40, 16, QLatin1Char('0'))}, {QStringLiteral("name"), name},
            {QStringLiteral("size"), 1000000.0 + i}, {QStringLiteral("files"), 1}, {QStringLiteral("contentType"), QStringLiteral("video")}};
}

struct FakeRats {
    RatsNode node;
    QString dir = freshDir(QStringLiteral("fake-rats"));
    QList<QJsonObject> answers;        // sent for every searchTorrent
    QList<QJsonObject> fileAnswers;    // sent for every searchFiles
    int delayMs = 0;
    int received = 0;                  // messages of any kind
    int searches = 0;
    bool start()
    {
        RatsNodeConfig c;
        c.protocol = QString::fromLatin1(kDefaultRatsProtocol);
        c.dht = c.mdns = c.pex = c.reconnect = c.holePunch = false;
        c.jsonTypes = {QStringLiteral("searchTorrent"), QStringLiteral("searchFiles"), QStringLiteral("client_info"), QStringLiteral("torrent"),
                       QStringLiteral("feed"), QStringLiteral("randomTorrents"), QStringLiteral("topTorrents")};
        c.dataDir = dir;
        QObject::connect(&node, &RatsNode::jsonReceived, &node, [this](const QString &from, const QString &type, const QJsonObject &) {
            ++received;
            if (type == QLatin1String("searchTorrent")) ++searches;
            const bool files = type == QLatin1String("searchFiles");
            if (!files && type != QLatin1String("searchTorrent")) return;
            QTimer::singleShot(delayMs, &node, [this, from, files] {
                for (const QJsonObject &a : files ? fileAnswers : answers)
                    node.sendJson(from, files ? QStringLiteral("searchFiles_response") : QStringLiteral("searchTorrent_response"), a);
            });
        });
        return node.start(c);
    }
    void tell(const QString &to, const QJsonObject &info) { node.sendJson(to, QStringLiteral("client_info"), info); }
    ~FakeRats()
    {
        node.stop();
        node.waitStopped(3000);
        QDir(dir).removeRecursively();
    }
    QString id() const { return node.nodeId(); }
};

struct Client {
    QString dir = freshDir(QStringLiteral("rats-map"));
    mx::SimpleSettings settings;
    std::unique_ptr<RatsSearchPlugin> plugin{static_cast<RatsSearchPlugin *>(mx::createRatsSearchPlugin())};
    Client()
    {
        settings.setValue(QStringLiteral("rats/listenPort"), 0);
        mx::PluginContext ctx;
        ctx.settings = &settings;
        ctx.profileDir = dir;
        ctx.dataDir = dir + QStringLiteral("/rats");
        ctx.clientVersion = QStringLiteral("6.13-test");
        plugin->init(ctx);
        plugin->start();
    }
    ~Client()
    {
        plugin->stop();
        plugin.reset();
        RatsNode::waitAllStopped(5000);
        QDir(dir).removeRecursively();
    }
    mx::NetworkMap map() const { return plugin->networkMap(); }
    mx::MapNode nodeOf(const FakeRats &f) const
    {
        for (const mx::MapNode &n : map().nodes)
            if (n.id == f.id()) return n;
        return {};
    }
    mx::MapStep stepOf(const FakeRats &f, int run = 0) const
    {
        for (const mx::MapStep &s : map().runs.value(run).steps)
            if (s.node == f.id()) return s;
        return {};
    }
    // links to it and waits until the plugin has greeted it
    bool link(FakeRats &f)
    {
        const int before = f.received;
        plugin->addServer(QStringLiteral("127.0.0.1:%1").arg(f.node.listenPort()), QString());
        return waitFor([&] { return f.received > before && nodeOf(f).since > 0; });
    }
    void search(quint32 id, const QString &text, int most = 2000)
    {
        mx::SearchQuery q;
        q.id = id;
        q.text = text;
        q.maxResults = most;
        plugin->search(q);
    }
};

const QString kBunny = QStringLiteral("big buck bunny");

} // namespace

class TstRatsMap : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("MX_OVERLAY_DISCOVERY", "0"); }

    // two peers with torrents in common, one that never answers
    void whoBroughtWhat()
    {
        FakeRats first, second, silent;
        for (int i = 0; i < 3; ++i) first.answers << torrent(i, QStringLiteral("Big Buck Bunny %1").arg(i));
        first.fileAnswers = {first.answers.first()};    // the same torrent for the names and for the files: one result
        for (int i = 1; i < 5; ++i) second.answers << torrent(i, QStringLiteral("Big Buck Bunny %1").arg(i));
        second.answers << torrent(90, QStringLiteral("Something else"));   // no match: not counted
        second.delayMs = 700;
        QVERIFY(first.start() && second.start() && silent.start());
        Client c;
        QVERIFY(c.plugin->hasMap());
        QVERIFY(c.map().nodes.isEmpty() && c.map().runs.isEmpty());
        QVERIFY(c.link(first) && c.link(second) && c.link(silent));
        QCOMPARE(c.nodeOf(first).state, int(rm::NotAsked));
        QCOMPARE(c.nodeOf(first).answerMs, -1);
        QVERIFY(!c.nodeOf(first).inbound && !c.nodeOf(first).address.isEmpty());

        c.search(1, kBunny);
        QCOMPARE(c.nodeOf(first).state, int(rm::Waiting));
        QCOMPARE(c.map().runs.size(), 1);
        QCOMPARE(c.map().runs.first().subject, kBunny);
        QCOMPARE(c.map().runs.first().asked, 3);
        QVERIFY(waitFor([&] { return c.stepOf(second).results == 2; }));
        QTest::qWait(300);
        QCOMPARE(c.stepOf(first).results, 3);
        QVERIFY(!c.stepOf(first).extra.contains(rm::kRepeated));
        QCOMPARE(c.stepOf(second).results, 2);
        QCOMPARE(c.stepOf(second).extra.value(rm::kRepeated).toInt(), 2);
        QCOMPARE(c.nodeOf(first).state, int(rm::GaveResults));
        QCOMPARE(c.nodeOf(second).extra.value(rm::kNew).toInt(), 2);
        QCOMPARE(c.nodeOf(silent).state, int(rm::Waiting));
        const mx::MapStep s = c.stepOf(second);
        QVERIFY2(s.answered - s.asked >= 650, qPrintable(QString::number(s.answered - s.asked)));
        QCOMPARE(c.nodeOf(second).answerMs, int(s.answered - s.asked));
        QVERIFY(c.nodeOf(first).answerMs < c.nodeOf(second).answerMs);
        QCOMPARE(c.map().runs.first().answered, 2);
        QCOMPARE(c.map().runs.first().results, 5);
        QCOMPARE(c.map().runs.first().ended, 0);

        c.plugin->cancelSearch(1);
        QVERIFY(c.map().runs.first().ended >= c.map().runs.first().started);
        QCOMPARE(c.nodeOf(silent).state, int(rm::GaveNothing));    // never "failed"
        QCOMPARE(c.nodeOf(silent).answerMs, -1);

        // only torrents another peer had: a second search, the slow one first in nothing
        second.answers = first.answers;
        c.search(2, kBunny);
        QVERIFY(waitFor([&] { return c.nodeOf(second).state == rm::NothingNew; }));
        QCOMPARE(c.map().runs.size(), 2);
        QCOMPARE(c.map().runs.first().results, 3);
        // the time of a peer is the average of its searches
        QCOMPARE(c.nodeOf(second).answerMs, int((c.stepOf(second, 0).answered - c.stepOf(second, 0).asked + c.stepOf(second, 1).answered - c.stepOf(second, 1).asked) / 2));
        // a peer that goes keeps its line in the search
        const QString gone = first.id();
        c.plugin->disconnectServer(gone);
        QVERIFY(waitFor([&] { return c.nodeOf(first).id.isEmpty(); }));
        QCOMPARE(c.stepOf(first).results, 3);

        // five searches are kept; clearing the history drops them, also the one that runs
        for (quint32 id = 3; id < 9; ++id) c.search(id, kBunny);
        QCOMPARE(c.map().runs.size(), int(mx::kMapUserRuns));
        c.plugin->forgetMapRuns();
        QVERIFY(c.map().runs.isEmpty());
        QTest::qWait(1000);
        QVERIFY(c.map().runs.isEmpty());
        QCOMPARE(c.nodeOf(second).state, int(rm::NotAsked));
        QVERIFY(c.nodeOf(second).answerMs > 0);
    }

    void onePeerComesDuringTheSearch()
    {
        FakeRats there, later;
        there.answers << torrent(1, QStringLiteral("Big Buck Bunny"));
        later.answers << torrent(2, QStringLiteral("Big Buck Bunny 2"));
        QVERIFY(there.start() && later.start());
        Client c;
        QVERIFY(c.link(there));
        c.search(1, kBunny);
        QTest::qWait(1200);
        QVERIFY(c.link(later));
        QVERIFY(waitFor([&] { return c.nodeOf(later).state == rm::GaveResults; }));
        const mx::MapRun run = c.map().runs.first();
        QVERIFY(c.stepOf(later).asked - run.started >= 1100);
        QVERIFY(c.stepOf(later).answered - c.stepOf(later).asked < 1000);   // counted from its own question
        c.plugin->cancelSearch(1);
        FakeRats after;
        QVERIFY(after.start() && c.link(after));
        QCOMPARE(c.nodeOf(after).state, int(rm::NotAsked));
    }

    // an answer does not say which search it belongs to: it counts for each one whose words it has
    void twoSearchesWithAWordInCommon()
    {
        FakeRats f;
        f.answers = {torrent(1, QStringLiteral("Big Buck Bunny")), torrent(2, QStringLiteral("Bunny hop"))};
        QVERIFY(f.start());
        Client c;
        QVERIFY(c.link(f));
        c.search(1, kBunny);
        c.search(2, QStringLiteral("bunny"));
        QVERIFY(waitFor([&] { return c.stepOf(f, 0).results == 2 && c.stepOf(f, 1).results == 1; }));
        QTest::qWait(300);
        QCOMPARE(c.map().runs.at(0).subject, QStringLiteral("bunny"));
        QCOMPARE(c.stepOf(f, 0).results, 2);
        QCOMPARE(c.stepOf(f, 1).results, 1);
        QVERIFY(!c.stepOf(f, 0).extra.contains(rm::kRepeated));   // the same peer again is no other peer
    }

    // what the search leaves out because it has its maximum is not called new
    void aboveTheMaximum()
    {
        FakeRats f;
        for (int i = 0; i < 8; ++i) f.answers << torrent(i, QStringLiteral("Big Buck Bunny %1").arg(i));
        QVERIFY(f.start());
        Client c;
        QVERIFY(c.link(f));
        c.search(1, kBunny, 5);
        QVERIFY(waitFor([&] { return c.map().runs.first().ended > 0; }));
        QCOMPARE(c.stepOf(f).results, 5);
        QCOMPARE(c.nodeOf(f).state, int(rm::GaveResults));
    }

    void whatAPeerClaims()
    {
        FakeRats f, other;
        QVERIFY(f.start() && other.start());
        Client c;
        QVERIFY(c.link(f) && c.link(other));
        QCOMPARE(c.nodeOf(f).extra.value(rm::kGotInfo).toBool(), false);
        QCOMPARE(c.nodeOf(f).size, -1);
        const QString me = c.plugin->node()->nodeId();
        f.tell(me, {{QStringLiteral("clientVersion"), QStringLiteral("2.0.31")}, {QStringLiteral("torrents"), 1e9}, {QStringLiteral("files"), 5e9}});
        other.tell(me, {{QStringLiteral("clientVersion"), QStringLiteral("Other\n\x07") + QString(500, QLatin1Char('x'))}, {QStringLiteral("torrents"), -7}});
        QVERIFY(waitFor([&] { return c.nodeOf(f).extra.value(rm::kGotInfo).toBool() && c.nodeOf(other).extra.value(rm::kGotInfo).toBool(); }));
        QCOMPARE(c.nodeOf(f).name, QStringLiteral("Rats Search 2.0.31"));
        QCOMPARE(c.nodeOf(f).size, Q_INT64_C(1000000000));   // a claim: the view keeps its dot small
        QCOMPARE(c.nodeOf(f).extra.value(rm::kFiles).toLongLong(), Q_INT64_C(5000000000));
        const mx::MapNode n = c.nodeOf(other);
        QVERIFY(n.name.startsWith(QStringLiteral("Other")) && n.name.size() <= mx::kMapTextMax);
        for (const QChar ch : n.name) QVERIFY(ch.isPrint());
        QCOMPARE(n.size, -1);
        // the rows of the list and the dots are the same peers
        QSet<QString> rows, dots;
        for (const mx::ServerEntry &e : c.plugin->servers()) rows << e.id;
        for (const mx::MapNode &d : c.map().nodes) dots << d.id;
        QCOMPARE(rows, dots);
        QCOMPARE(c.map().figures.value(rm::kMaxLinks).toInt(), 30);
        QVERIFY(!c.map().figures.contains(rm::kDhtNodes));   // no DHT here
        QVERIFY(!c.map().figures.contains(rm::kReachable));  // nobody called yet, and it is too early to say so
        FakeRats caller;
        QVERIFY(caller.start());
        caller.node.connectTo(QStringLiteral("127.0.0.1:%1").arg(c.plugin->node()->listenPort()));
        QVERIFY(waitFor([&] { return c.nodeOf(caller).inbound; }));
        QCOMPARE(c.map().figures.value(rm::kReachable).toBool(), true);
    }

    // reading the map: no message reaches a peer, no byte is counted, nothing changes, and it is quick
    void readingSendsNothing()
    {
        FakeRats a, b;
        a.answers << torrent(1, QStringLiteral("Big Buck Bunny"));
        QVERIFY(a.start() && b.start());
        Client c;
        QVERIFY(c.link(a) && c.link(b));
        c.search(1, kBunny);
        QVERIFY(waitFor([&] { return a.searches == 1 && b.searches == 1 && c.stepOf(a).results == 1; }));
        QTest::qWait(500);
        const int gotA = a.received, gotB = b.received;
        const mx::NetworkMap before = c.map();
        QElapsedTimer t;
        t.start();
        c.plugin->setMapWatched(true);
        for (int i = 0; i < 200; ++i) {
            QVERIFY(c.plugin->networkMap() == before);
            c.plugin->mapCounters();
        }
        c.plugin->setMapWatched(false);
        qInfo("200 reads: %lld ms", t.elapsed());
        QVERIFY(t.elapsed() < 200 * 20);
        QTest::qWait(1000);
        QCOMPARE(a.received, gotA);
        QCOMPARE(b.received, gotB);
        c.plugin->stop();
        QVERIFY(c.map().nodes.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TstRatsMap)
#include "tst_rats_map.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the web search indexes (docs/designs/network-maps/web.md): what is noted of a search and of the last
// day, that reading it sends nothing, and what Switch On, Switch Off, Try Now and Remove of its tab do.
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QTemporaryDir>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QSignalSpy>
#include <QtTest/QTest>

#include "mx/maps/web_map.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"
#include "web_search_plugin.h"

using namespace mx;
using namespace mx::web;
namespace wm = mx::webmap;

// an index without a network: the test says what it answers
class FakeIndex : public SearchBackend {
public:
    explicit FakeIndex(const QString &id) : m_id(id) {}
    QString id() const override { return m_id; }
    QString displayName() const override { return m_id.toUpper(); }
    QString description() const override { return m_id + QStringLiteral(".example"); }
    QString address() const override { return QStringLiteral("https://%1.example/").arg(m_id); }
    bool accepts(const BackendQuery &q) const override { return q.type != refused; }
    void search(const BackendQuery &q) override { ++searches; emit asked(q.searchId); }
    void cancel(quint32) override { ++cancels; }
    void cancelAll() override {}
    void probe() override { ++probes; }
    bool canProbe() const override { return true; }

    void rows(quint32 search, const QList<QByteArray> &hashes)
    {
        QList<TorrentRecord> l;
        for (const QByteArray &h : hashes) {
            TorrentRecord r;
            r.providerId = m_id;
            r.name = QStringLiteral("open movie ") + QString::fromLatin1(h);
            if (h.startsWith("web")) r.httpUrl = QStringLiteral("https://files.example/") + QString::fromLatin1(h);   // no hash
            else r.btih = h.leftJustified(20, '0');
            l << r;
        }
        emit results(search, l);
    }
    void done(quint32 search, int found) { markOk(120, found); emit finished(search, true, QString()); }
    void fails(quint32 search)
    {
        markFailed(MX_TT("HTTP %1, refused by the site").num(403), 80, 0, FailKind::Refused);
        if (search) emit finished(search, false, m_health.lastError);
    }
    void failsBetweenSearches() { fails(0); }

    MediaType refused = MediaType::Software;
    int searches = 0, probes = 0, cancels = 0;

private:
    QString m_id;
};

// counts who connects, and answers every request with an empty list
class Counter : public QObject {
public:
    Counter()
    {
        server.listen(QHostAddress::LocalHost, 0);
        connect(&server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = server.nextPendingConnection()) {
                ++connections;
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
                connect(s, &QTcpSocket::readyRead, s, [s] {
                    if (!s->readAll().contains("\r\n\r\n")) return;
                    s->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: close\r\n\r\n[]");
                    s->disconnectFromHost();
                });
            }
        });
    }
    QTcpServer server;
    int connections = 0;
};

static QByteArray definition(const QString &id, const QString &base = QStringLiteral("https://index.example"))
{
    return QStringLiteral("{\"id\":\"%1\",\"name\":\"Index %1\",\"request\":{\"url\":\"%2/%1?q={query}\"},\"limits\":{\"minIntervalMs\":0},"
                          "\"response\":{\"format\":\"json\",\"fields\":{\"name\":\"name\",\"infoHash\":\"info_hash\"}}}").arg(id, base).toUtf8();
}

class TstWebMap : public QObject {
    Q_OBJECT

    struct Setup {
        QTemporaryDir dir;
        SimpleSettings settings;
        WebSearchPlugin plugin;
        QHash<QString, FakeIndex *> index;
        explicit Setup(const QStringList &ids, const QByteArray &builtin = "[]")
        {
            settings.setValue(wkeys::ProbeOnStart, false);
            PluginContext ctx;
            ctx.settings = &settings;
            ctx.dataDir = dir.path();
            plugin.setBuiltinProviders(builtin);
            plugin.init(ctx);
            for (const QString &id : ids) {
                index.insert(id, new FakeIndex(id));
                plugin.addBackend(index.value(id));
            }
            plugin.start();
        }
        void search(quint32 id, MediaType type = MediaType::Any, bool background = false)
        {
            SearchQuery q;
            q.id = id;
            q.text = QStringLiteral("open movie");
            q.type = type;
            q.background = background;
            plugin.search(q);
        }
        MapStep step(const QString &id, int run = 0) const
        {
            const NetworkMap m = plugin.networkMap();
            if (run < m.runs.size())
                for (const MapStep &s : m.runs.at(run).steps)
                    if (s.node == id) return s;
            return {};
        }
        MapNode node(const QString &id) const
        {
            for (const MapNode &n : plugin.networkMap().nodes)
                if (n.id == id) return n;
            return {};
        }
    };
    static QStringList abc() { return {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}; }

private slots:
    void theDayMovesOn()
    {
        const qint64 t0 = 1000 * wm::kFieldMs + 5;
        DayFields d;
        QCOMPARE(d.answered(t0), QByteArray(48, '\0'));
        d.note(true, t0);
        d.note(true, t0 + 1);
        d.note(false, t0 + 2);
        QCOMPARE(int(d.answered(t0).back()), 2);
        QCOMPARE(int(d.failed(t0).back()), 1);
        // reading later moves the fields, and changes nothing that is kept
        const qint64 later = t0 + 3 * wm::kFieldMs;
        QCOMPARE(int(d.answered(later).at(44)), 2);
        QCOMPARE(d.answered(later).count('\0'), 47);
        QCOMPARE(int(d.answered(t0).back()), 2);
        d.note(true, later);
        QCOMPARE(int(d.answered(later).at(44)), 2);
        QCOMPARE(int(d.answered(later).back()), 1);
        QCOMPARE(int(d.answered(t0 + 47 * wm::kFieldMs).front()), 2);     // the oldest field
        QCOMPARE(int(d.failed(t0 + 48 * wm::kFieldMs).count('\0')), 48);  // a day later it is gone
        d.note(false, later - 2 * wm::kFieldMs);                          // the clock was set back
        QCOMPARE(int(d.failed(later).back()), 1);
        for (int i = 0; i < 400; ++i) d.note(true, later);
        QCOMPARE(int(quint8(d.answered(later).back())), 255);
    }

    void aSearch()
    {
        Setup s(QStringList(abc()) << QStringLiteral("off") << QStringLiteral("bad") << QStringLiteral("audio"));
        s.plugin.disconnectServer(QStringLiteral("off"));
        s.index[QStringLiteral("bad")]->failsBetweenSearches();
        s.index[QStringLiteral("audio")]->refused = MediaType::Video;
        const qint64 before = QDateTime::currentMSecsSinceEpoch();
        s.search(7, MediaType::Video);
        FakeIndex *a = s.index[QStringLiteral("a")], *b = s.index[QStringLiteral("b")], *c = s.index[QStringLiteral("c")];
        QCOMPARE(a->searches + b->searches + c->searches, 3);

        // still running: what is there so far
        a->rows(7, {"one", "two", "web1"});
        QCOMPARE(s.step(QStringLiteral("a")).results, 3);
        QCOMPARE(s.step(QStringLiteral("a")).state, int(wm::Waiting));
        QCOMPARE(s.plugin.networkMap().runs.first().ended, 0);
        QTest::qWait(5);
        b->rows(7, {"two", "three"});
        a->done(7, 3);
        b->done(7, 2);
        c->fails(7);

        const NetworkMap m = s.plugin.networkMap();
        QCOMPARE(m.net, Net::Web);
        QCOMPARE(m.runs.size(), 1);
        const MapRun run = m.runs.first();
        QCOMPARE(run.subject, QStringLiteral("open movie"));
        QVERIFY(run.started >= before && run.ended >= run.started);
        QCOMPARE(run.asked, 3);
        QCOMPARE(run.answered, 2);
        QCOMPARE(run.results, 4);                 // one, two, web1, three
        QCOMPARE(run.steps.size(), 6);

        const MapStep sa = s.step(QStringLiteral("a")), sb = s.step(QStringLiteral("b")), sc = s.step(QStringLiteral("c"));
        QCOMPARE(sa.state, int(wm::Found));
        QCOMPARE(sa.results, 3);
        QCOMPARE(sa.extra.value(wm::OnlyHere).toInt(), 2);
        QCOMPARE(sa.extra.value(wm::NoHash).toInt(), 1);
        QCOMPARE(sa.extra.value(wm::Name).toString(), QStringLiteral("A"));
        QCOMPARE(sb.extra.value(wm::OnlyHere).toInt(), 1);
        QVERIFY(!sb.extra.contains(wm::NoHash));
        QVERIFY(sa.heardOf >= run.started && sa.asked >= sa.heardOf && sa.answered >= sa.asked);
        QVERIFY(sb.answered > sa.answered && sb.extra.value(wm::Ended).toLongLong() >= sb.answered);
        QCOMPARE(sc.state, int(wm::Failed));
        QCOMPARE(sc.answered, 0);
        QCOMPARE(sc.extra.value(wm::FailureKind).toInt(), int(wm::Refused));
        QCOMPARE(wm::reasonOf(sc.extra).english(), QStringLiteral("HTTP 403, refused by the site"));

        // why the others were not asked
        const auto why = [&s](const char *id) { return s.step(QLatin1String(id)).extra.value(wm::NotAskedFor).toInt(); };
        QCOMPARE(why("off"), int(wm::SwitchedOff));
        QCOMPARE(why("bad"), int(wm::WaitsAfterFailure));
        QCOMPARE(why("audio"), int(wm::WrongKind));
        QCOMPARE(s.step(QStringLiteral("off")).state, int(wm::NotAsked));
        QCOMPARE(s.step(QStringLiteral("off")).asked, 0);
        QVERIFY(s.step(QStringLiteral("bad")).extra.value(wm::NextTry).toLongLong() > before);

        // the indexes themselves
        const MapNode na = s.node(QStringLiteral("a")), nc = s.node(QStringLiteral("c"));
        QCOMPARE(na.state, int(wm::Answers));
        QCOMPARE(na.answerMs, 120);
        QVERIFY(na.heard >= before);
        QCOMPARE(na.extra.value(wm::LastCount).toInt(), 3);
        QCOMPARE(int(na.extra.value(wm::Answered).toByteArray().back()), 1);
        QCOMPARE(nc.state, int(wm::Fails));
        QCOMPARE(nc.answerMs, -1);                // how long a failure took is no answer time
        QCOMPARE(int(nc.extra.value(wm::FailedCount).toByteArray().back()), 1);
        QVERIFY(nc.extra.value(wm::NextTry).toLongLong() > before);
        QCOMPARE(s.node(QStringLiteral("off")).state, int(wm::Off));
        QCOMPARE(s.node(QStringLiteral("audio")).state, int(wm::NotChecked));
        // every row of the list and every node are the same index
        QStringList rows, nodes;
        for (const ServerEntry &e : s.plugin.servers()) rows << e.id;
        for (const MapNode &n : m.nodes) nodes << n.id;
        QCOMPARE(rows, nodes);

        // half an hour later: the fields moved, the rest is the same
        const NetworkMap later = s.plugin.mapAt(m.taken + wm::kFieldMs);
        QCOMPARE(int(later.nodes.first().extra.value(wm::Answered).toByteArray().at(46)), 1);
        QCOMPARE(later.figures.value(wm::DayFrom).toLongLong() - m.figures.value(wm::DayFrom).toLongLong(), wm::kFieldMs);
        QCOMPARE(later.runs, m.runs);
    }

    void searchesThatEndEarly()
    {
        // the user stops it
        Setup s(abc());
        s.search(1);
        s.index[QStringLiteral("a")]->rows(1, {"one"});
        s.index[QStringLiteral("b")]->done(1, 0);
        s.plugin.cancelSearch(1);
        QCOMPARE(s.step(QStringLiteral("a")).state, int(wm::Stopped));
        QCOMPARE(s.step(QStringLiteral("a")).results, 1);
        QCOMPARE(s.step(QStringLiteral("b")).state, int(wm::Nothing));
        QVERIFY(s.step(QStringLiteral("b")).answered > 0);
        QVERIFY(s.plugin.networkMap().runs.first().ended > 0);

        // an index is switched off while the search waits for it
        s.search(2);
        s.plugin.disconnectServer(QStringLiteral("c"));
        QCOMPARE(s.step(QStringLiteral("c")).state, int(wm::Stopped));
        QCOMPARE(s.step(QStringLiteral("a")).state, int(wm::Waiting));

        // the time of the search is over (3 seconds is the shortest)
        s.settings.setValue(wkeys::TimeoutSec, 1);
        s.search(3);
        QSignalSpy done(&s.plugin, &NetworkPlugin::searchDone);
        QVERIFY(done.wait(6000));
        QCOMPARE(s.step(QStringLiteral("a")).state, int(wm::OutOfTime));

        // the network is switched off
        s.search(4);
        s.plugin.stop();
        QCOMPARE(s.step(QStringLiteral("a")).state, int(wm::Stopped));
        QCOMPARE(s.plugin.networkMap().runs.size(), 4);
    }

    void whichSearchesAreKept()
    {
        Setup s({QStringLiteral("a")});
        s.search(1, MediaType::Any, true);        // a download looks for sources: not the user's search
        QVERIFY(s.plugin.networkMap().runs.isEmpty());
        for (quint32 i = 2; i < 9; ++i) {
            s.search(i);
            s.index[QStringLiteral("a")]->done(i, 0);
        }
        QCOMPARE(s.plugin.networkMap().runs.size(), kMapUserRuns);
        QCOMPARE(s.plugin.networkMap().runs.first().id, QStringLiteral("8"));
        // no index is left to ask: the search is there all the same and says why
        s.plugin.disconnectServer(QStringLiteral("a"));
        s.search(20);
        QCOMPARE(s.plugin.networkMap().runs.first().asked, 0);
        QVERIFY(s.plugin.networkMap().runs.first().ended > 0);
        QCOMPARE(s.step(QStringLiteral("a")).extra.value(wm::NotAskedFor).toInt(), int(wm::SwitchedOff));
        // the user clears the history, also while a search runs
        s.plugin.connectServer(QStringLiteral("a"));
        s.search(21);
        s.plugin.forgetMapRuns();
        QVERIFY(s.plugin.networkMap().runs.isEmpty());
        s.index[QStringLiteral("a")]->rows(21, {"one"});
        s.index[QStringLiteral("a")]->done(21, 1);
        QVERIFY(s.plugin.networkMap().runs.isEmpty());
    }

    void readingSendsNothing()
    {
        Counter http;
        const QString base = QStringLiteral("http://127.0.0.1:%1").arg(http.server.serverPort());
        Setup s({QStringLiteral("a")}, "[" + definition(QStringLiteral("x"), base) + "," + definition(QStringLiteral("y"), base) + "]");
        s.index[QStringLiteral("a")]->failsBetweenSearches();
        const QStringList files = QDir(s.dir.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
        QVERIFY(s.plugin.hasMap());
        s.plugin.setMapWatched(true);
        const NetworkMap first = s.plugin.networkMap();
        QCOMPARE(first.nodes.size(), 3);
        for (int i = 0; i < 200; ++i) {
            // nothing happened: the same map, so the page has nothing to draw (the error text is compared too)
            const NetworkMap again = s.plugin.networkMap();
            if (wm::fieldOf(again.taken) == wm::fieldOf(first.taken)) QVERIFY(again == first);
            s.plugin.mapCounters();
        }
        QTest::qWait(300);
        QCOMPARE(http.connections, 0);
        QCOMPARE(s.index[QStringLiteral("a")]->searches + s.index[QStringLiteral("a")]->probes, 0);
        QCOMPARE(QDir(s.dir.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), files);
        // the counter works: a search does connect, and the real provider says when its request left
        QSignalSpy done(&s.plugin, &NetworkPlugin::searchDone);
        s.search(1);
        QVERIFY(done.wait(5000));
        QCOMPARE(http.connections, 2);
        QCOMPARE(s.step(QStringLiteral("x")).state, int(wm::Nothing));
        QVERIFY(s.step(QStringLiteral("x")).asked >= s.step(QStringLiteral("x")).heardOf);
        QVERIFY(s.step(QStringLiteral("x")).asked > 0);
    }

    void switchOnSwitchOffTryNow()
    {
        Setup s(abc());
        FakeIndex *a = s.index[QStringLiteral("a")];
        s.index[QStringLiteral("b")]->done(0, 1);  // not every index fails: the connection works
        a->failsBetweenSearches();
        a->failsBetweenSearches();
        // Try Now: this one index is asked, once, and what is known of it stays until it answers
        s.plugin.connectServer(QStringLiteral("a"));
        QCOMPARE(a->probes, 1);
        QCOMPARE(s.index[QStringLiteral("b")]->probes + s.index[QStringLiteral("c")]->probes, 0);
        QCOMPARE(s.node(QStringLiteral("a")).state, int(wm::Fails));
        QCOMPARE(s.node(QStringLiteral("a")).extra.value(wm::Failures).toInt(), 2);
        s.search(1);
        QCOMPARE(a->searches, 0);                  // so no search waits for it
        // Switch Off: no search asks it, also after a restart
        s.plugin.disconnectServer(QStringLiteral("a"));
        QCOMPARE(s.node(QStringLiteral("a")).state, int(wm::Off));
        QCOMPARE(s.settings.value(wkeys::ProviderEnabled).toMap().value(QStringLiteral("a")).toBool(), false);
        // Switch On: a new start for it, but the day it had stays
        s.plugin.connectServer(QStringLiteral("a"));
        QCOMPARE(s.node(QStringLiteral("a")).state, int(wm::NotChecked));
        QCOMPARE(a->probes, 2);
        QCOMPARE(int(s.node(QStringLiteral("a")).extra.value(wm::FailedCount).toByteArray().back()), 2);
        QCOMPARE(s.settings.value(wkeys::ProviderEnabled).toMap().value(QStringLiteral("a")).toBool(), true);
        s.search(2);
        QCOMPARE(a->searches, 1);
    }

    // the page offers Remove where ServerEntry::isStatic is set: only where the index is gone afterwards
    void removeIsOfferedWhereItRemoves()
    {
        Setup s({}, "[" + definition(QStringLiteral("built")) + "]");
        QString error;
        QVERIFY2(s.plugin.installProviderFile(definition(QStringLiteral("mine")), QStringLiteral("mine.json"), &error), qPrintable(error));
        QVERIFY2(s.plugin.installProviderFile("[" + definition(QStringLiteral("two1")) + "," + definition(QStringLiteral("two2")) + "]",
                                              QStringLiteral("two.json"), &error), qPrintable(error));
        QVERIFY(s.plugin.installProviderFile("{\"id\":\"built\",\"name\":\"Renamed\"}", QStringLiteral("built.json"), &error));
        QStringList offered;
        for (const ServerEntry &e : s.plugin.servers())
            if (e.isStatic) offered << e.id;
        QCOMPARE(offered, QStringList{QStringLiteral("mine")});
        s.plugin.removeServer(QStringLiteral("mine"));
        QVERIFY(!s.plugin.backend(QStringLiteral("mine")));
        QVERIFY(!QFile::exists(s.plugin.providersDir() + QStringLiteral("/mine.json")));
        // the others are only switched off, their files stay
        for (const char *id : {"built", "two1"}) {
            s.plugin.removeServer(QLatin1String(id));
            QVERIFY(s.plugin.backend(QLatin1String(id)));
            QVERIFY(!s.plugin.backend(QLatin1String(id))->isEnabled());
        }
        QVERIFY(QFile::exists(s.plugin.providersDir() + QStringLiteral("/two.json")));
        QVERIFY(s.plugin.backend(QStringLiteral("two2"))->isEnabled());
    }
};

QTEST_GUILESS_MAIN(TstWebMap)
#include "tst_web_map.moc"

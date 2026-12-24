// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The map of the tab "Gnutella" (docs/designs/network-maps/gnutella.md) from the real plugin: one leaf on two
// ultrapeer stubs (up_stub.h). Who answered, by hops and ultrapeer; messages by kind; whether a link has the search table as
// it is now; that reading the map sends nothing and that no word of others' searches is in it.
#include "gnut_plugin_impl.h"
#include "test_support.h"
#include "up_stub.h"

#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>

using namespace mx::gnut;
using namespace gnuttest;
namespace gm = mx::gnutmap;

namespace {
QByteArray guidOf(char c) { return QByteArray(16, c); }

Message hitMessage(const QByteArray &query, int hops, const QByteArray &user, const HostPort &at, const QStringList &names, bool firewalled = false, bool busy = false)
{
    QList<HitResult> results;
    for (const QString &n : names) {
        HitResult r;
        r.index = quint32(results.size() + 1);
        r.size = 5000;
        r.name = n;
        results << r;
    }
    HitTrailer t;
    t.serventGuid = user;
    t.firewalled = firewalled;
    t.busy = busy;
    Message m = Message::make(MsgQueryHit, buildQueryHitPayload(at, 100, results, t), 3, query);
    m.hops = quint8(hops);
    return m;
}

// every text of a map, to look for what must not be in it
QString allTexts(const mx::NetworkMap &m)
{
    QStringList l;
    const auto add = [&l](const QVariantMap &v) {
        for (auto it = v.begin(); it != v.end(); ++it) l << it.key() << it.value().toString();
    };
    for (const mx::MapNode &n : m.nodes) {
        l << n.id << n.name << n.address << n.via;
        add(n.extra);
    }
    for (const mx::MapRun &r : m.runs) {
        l << r.subject;
        for (const mx::MapStep &s : r.steps) {
            l << s.node << s.from;
            add(s.extra);
        }
    }
    add(m.figures);
    return l.join(QLatin1Char('\n'));
}
} // namespace

class TstGnutellaMap : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    UpStub m_one, m_two;
    MemSettings m_settings;
    FileLibrary m_lib;
    CountingLimiter m_limiter;
    std::unique_ptr<GnutellaPlugin> m_plugin;

    QString idOf(const UpStub &u) const { return QStringLiteral("127.0.0.1:%1").arg(u.port()); }
    qint64 counter(const char *name) const
    {
        for (const mx::MapCounter &c : m_plugin->mapCounters())
            if (c.name == QLatin1String(name)) return c.value;
        return -1;
    }
    mx::MapNode node(const UpStub &u) const
    {
        for (const mx::MapNode &n : m_plugin->networkMap().nodes)
            if (n.id == idOf(u)) return n;
        return {};
    }
    // starts a search and returns the ID its answers must carry
    QByteArray search(quint32 id, const QString &words, bool background = false)
    {
        mx::SearchQuery q;
        q.id = id;
        q.text = words;
        q.background = background;
        const auto queries = [](const UpStub &u) {
            QList<QByteArray> l;
            for (const Message &m : u.peers.first()->received) if (m.type == MsgQuery) l << m.guid;
            return l;
        };
        const int before = int(queries(m_one).size());
        m_plugin->search(q);
        if (!QTest::qWaitFor([&] { return queries(m_one).size() > before; }, 5000)) return {};
        return queries(m_one).last();
    }
    int received() const { return int(m_one.peers.first()->received.size() + m_two.peers.first()->received.size()); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_settings.setValue(QStringLiteral("gnutella/enabled"), true);
        m_settings.setValue(QStringLiteral("gnutella/port"), 0);
        m_settings.setValue(QStringLiteral("gnutella/maxUltrapeers"), 2);
        m_settings.setValue(QStringLiteral("gnutella/bootstrapHosts"), QStringList{idOf(m_one), idOf(m_two)});
        m_settings.setValue(QStringLiteral("gnutella/autoBootstrap"), false);
        m_settings.setValue(QStringLiteral("connection/firewalled"), QStringLiteral("open"));
        m_plugin = std::make_unique<GnutellaPlugin>();
        m_plugin->init(makeContext(&m_settings, &m_lib, &m_limiter, m_dir.filePath(QStringLiteral("a"))));
        const QString p = m_dir.filePath(QStringLiteral("share/a commons song.bin"));
        QVERIFY(writeFile(p, makeTestData(4000, 3)));
        m_plugin->setSharedFiles({m_lib.addFile(p)});
        QVERIFY(m_plugin->hasMap());
        QVERIFY(m_plugin->networkMap().nodes.isEmpty());
        m_plugin->start();
        QTRY_COMPARE_WITH_TIMEOUT(m_plugin->connectedCount(), 2, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(m_one.peers.size() == 1 && m_one.peers.first()->qrp.complete(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(m_two.peers.size() == 1 && m_two.peers.first()->qrp.complete(), 10000);
    }

    void theLinks()
    {
        const mx::NetworkMap m = m_plugin->networkMap();
        QCOMPARE(m.net, mx::Net::Gnutella);
        QCOMPARE(m.nodes.size(), 2);
        QStringList servers;
        for (const mx::ServerEntry &e : m_plugin->servers()) servers << e.id;
        for (const mx::MapNode &n : m.nodes) {
            QVERIFY(servers.contains(n.id));             // one row of the list with the server
            QCOMPARE(n.kind, int(gm::Kind::Ultrapeer));
            QCOMPARE(n.state, int(gm::Link::Linked));
            QCOMPARE(n.name, QStringLiteral("StubUP/1.0"));
            QVERIFY(qAbs(QDateTime::currentMSecsSinceEpoch() - n.since) < 60000);
            QCOMPARE(n.extra.value(gm::xTable).toInt(), int(gm::Table::Current));
            QVERIFY(n.extra.value(gm::xDeflate).toBool());
            QVERIFY(n.extra.value(gm::xBytesIn).toLongLong() > 0);
        }
        const int used = m.figures.value(gm::figSlotsUsed).toInt();
        QVERIFY(used > 0);
        QCOMPARE(m.figures.value(gm::figSlots).toInt(), 65536);
        QCOMPARE(m.figures.value(gm::figFiles).toInt(), 1);
        QCOMPARE(m.figures.value(gm::figWanted).toInt(), 2);
        QCOMPARE(m.figures.value(gm::figFirewalled).toBool(), false);
        QVERIFY(m.figures.value(gm::figKnown).toInt() >= 2);
        const QByteArray cells = m.figures.value(gm::figCells).toByteArray();
        QCOMPARE(cells.size(), gm::kCells);
        int sum = 0;
        for (const char c : cells) sum += quint8(c);
        QCOMPARE(sum, used);
        QVERIFY(m.runs.isEmpty());
    }

    void whoAnswered()
    {
        const QByteArray guid = search(1, QStringLiteral("commons song"));
        QCOMPARE(guid.size(), 16);
        const QString a = QStringLiteral("commons song a.mp3"), b = QStringLiteral("commons song b.mp3");
        UpStub::Peer *one = m_one.peers.first(), *two = m_two.peers.first();
        m_one.sendTo(one, hitMessage(guid, 3, guidOf('a'), HostPort{0xCB007105, 6346}, {a, b}));             // 203.0.113.5
        m_one.sendTo(one, hitMessage(guid, 1, guidOf('b'), HostPort{0xCB007106, 6346}, {a}, true));
        m_one.sendTo(one, hitMessage(guid, 200, guidOf('c'), HostPort{0xCB007107, 6346}, {a}, true, true));  // a wild claim
        m_one.sendTo(one, hitMessage(guid, 2, guidOf('d'), HostPort{0, 0}, {a}));                            // no address
        m_one.sendTo(one, hitMessage(guid, 2, guidOf('e'), HostPort{0xCB007109, 6346}, {QStringLiteral("unasked.exe")}));
        m_one.sendTo(one, hitMessage(guid, 1, m_plugin->serventGuid(), HostPort{0xCB007110, 6346}, {a}));    // ourselves
        QTRY_COMPARE_WITH_TIMEOUT(m_plugin->networkMap().runs.value(0).steps.size(), 5, 5000);
        // the first user again, through the other ultrapeer: a shorter way, one new file and one that is known
        m_two.sendTo(two, hitMessage(guid, 2, guidOf('a'), HostPort{0xCB007105, 6346}, {a, b, QStringLiteral("commons song c.mp3")}));
        QTRY_COMPARE_WITH_TIMEOUT(m_plugin->networkMap().runs.value(0).steps.value(0).results, 3, 5000);

        const mx::NetworkMap m = m_plugin->networkMap();
        QCOMPARE(m.runs.size(), 1);
        const mx::MapRun r = m.runs.first();
        QCOMPARE(r.subject, QStringLiteral("commons song"));
        QCOMPARE(r.asked, 2);
        QCOMPARE(r.answered, 5);
        QCOMPARE(r.results, 6);
        QCOMPARE(r.ended, qint64(0));
        const auto step = [&r](char c) {
            for (const mx::MapStep &s : r.steps) if (s.node == guidHex(guidOf(c))) return s;
            return mx::MapStep();
        };
        QCOMPARE(step('a').from, idOf(m_two));
        QCOMPARE(step('a').extra.value(gm::xHops).toInt(), 2);
        QCOMPARE(step('a').state, int(gm::Answer::Direct));
        QCOMPARE(step('a').extra.value(gm::xAddress).toString(), QStringLiteral("203.0.113.5:6346"));
        QCOMPARE(step('a').extra.value(gm::xProgram).toString(), QStringLiteral("OctoMX"));
        QVERIFY(step('a').answered >= r.started);
        QCOMPARE(step('b').from, idOf(m_one));
        QCOMPARE(step('b').state, int(gm::Answer::Firewalled));
        QCOMPARE(step('c').state, int(gm::Answer::Busy));
        QVERIFY(step('c').extra.value(gm::xFirewalled).toBool());
        QCOMPARE(step('c').extra.value(gm::xHops).toInt(), gm::kFarthest);
        QCOMPARE(step('d').state, int(gm::Answer::Firewalled));          // nobody can connect to it
        QVERIFY(step('d').extra.value(gm::xAddress).toString().isEmpty());
        QCOMPARE(step('e').results, 0);                                  // answered, with nothing that matches
        QCOMPARE(node(m_one).extra.value(gm::xFound).toInt(), 4);
        QCOMPARE(node(m_two).extra.value(gm::xFound).toInt(), 1);

        m_plugin->cancelSearch(1);
        QVERIFY(m_plugin->networkMap().runs.first().ended >= r.started);
        m_one.sendTo(one, hitMessage(guid, 1, guidOf('f'), HostPort{0xCB007120, 6346}, {a}));
        QTest::qWait(300);
        QCOMPARE(m_plugin->networkMap().runs.first().steps.size(), 5);   // over: as in the list of results
    }

    void searchesOfTheProgramAreNotKept()
    {
        QCOMPARE(search(2, QStringLiteral("looking for sources"), true).size(), 16);
        QCOMPARE(m_plugin->networkMap().runs.size(), 1);
        m_plugin->cancelSearch(2);
    }

    void messagesByKind()
    {
        const qint64 queries = counter("in.query"), pushes = counter("in.push"), other = counter("in.other"), pings = counter("in.ping");
        QVERIFY(counter("out.query") >= 4);          // two searches to two ultrapeers
        QVERIFY(counter("out.table") >= 4);          // a reset and at least one part to each
        QVERIFY(counter("in.hit") >= 8);
        QCOMPARE(counter("in.table"), qint64(0));
        QCOMPARE(m_plugin->mapCounters().size(), 12);
        UpStub::Peer *one = m_one.peers.first();
        QueryMsg q;
        q.flags = QfMark;
        q.text = QStringLiteral("zebra secretword");
        for (int i = 0; i < 3; ++i) m_one.sendTo(one, Message::make(MsgQuery, buildQueryPayload(q), 3));
        PushMsg push;
        push.serventGuid = guidOf('x');
        push.ip = 0x7f000001;
        push.port = 9;
        m_one.sendTo(one, Message::make(MsgPush, buildPushPayload(push), 3));
        m_one.sendTo(one, Message::make(MsgPing, QByteArray(), 1));
        m_one.sendTo(one, Message::make(MsgVendor, buildVendorPayload("BEAR", 4, 1, QByteArray(1, '\0')), 1));   // hops flow 0
        QTRY_COMPARE_WITH_TIMEOUT(counter("in.other"), other + 1, 5000);
        QCOMPARE(counter("in.query"), queries + 3);
        QCOMPARE(counter("in.push"), pushes + 1);
        QCOMPARE(counter("in.ping"), pings + 1);
        QVERIFY(node(m_one).extra.value(gm::xNoQueries).toBool());
        QVERIFY(!node(m_two).extra.value(gm::xNoQueries).toBool());
        // what others search for is counted and nowhere in the map
        const QString texts = allTexts(m_plugin->networkMap());
        QVERIFY(texts.contains(QStringLiteral("commons song")));
        QVERIFY(!texts.contains(QStringLiteral("zebra")) && !texts.contains(QStringLiteral("secretword")));
    }

    void readingSendsNothing()
    {
        QTest::qWait(300);                           // what is on its way arrives
        const int before = received();
        const auto sent = [this] {
            qint64 n = 0;
            for (const mx::MapCounter &c : m_plugin->mapCounters()) if (c.name.startsWith(QLatin1String("out."))) n += c.value;
            return n;
        };
        const qint64 messages = sent();
        const qint64 bytes = node(m_one).extra.value(gm::xBytesOut).toLongLong() + node(m_two).extra.value(gm::xBytesOut).toLongLong();
        m_plugin->setMapWatched(true);
        QElapsedTimer t;
        t.start();
        mx::NetworkMap first = m_plugin->networkMap();
        for (int i = 0; i < 99; ++i) QCOMPARE(m_plugin->networkMap(), first);     // nothing in it grows by itself
        QVERIFY2(t.elapsed() < 2000, qPrintable(QStringLiteral("100 reads took %1 ms").arg(t.elapsed())));
        QCOMPARE(sent(), messages);
        QTest::qWait(500);
        QCOMPARE(received(), before);
        QCOMPARE(sent(), messages);
        QCOMPARE(node(m_one).extra.value(gm::xBytesOut).toLongLong() + node(m_two).extra.value(gm::xBytesOut).toLongLong(), bytes);
        m_plugin->setMapWatched(false);
    }

    void aChangedShareMakesTheTableOld()
    {
        const QByteArray cells = m_plugin->networkMap().figures.value(gm::figCells).toByteArray();
        const QString p = m_dir.filePath(QStringLiteral("share/another melody.bin"));
        QVERIFY(writeFile(p, makeTestData(4100, 4)));
        m_lib.addFile(p);
        m_plugin->setSharedFiles(m_lib.sharedFiles());
        QCOMPARE(node(m_one).extra.value(gm::xTable).toInt(), int(gm::Table::Old));
        QVERIFY(m_plugin->networkMap().figures.value(gm::figCells).toByteArray() != cells);
        QTRY_COMPARE_WITH_TIMEOUT(node(m_one).extra.value(gm::xTable).toInt(), int(gm::Table::Current), 10000);
        QCOMPARE(node(m_two).extra.value(gm::xTable).toInt(), int(gm::Table::Current));
    }

    void limits()
    {
        MapSearches s;
        for (quint32 id = 1; id <= 7; ++id) s.started(id, QStringLiteral("  words\n%1 ").arg(id), id);
        QCOMPARE(s.runs().size(), mx::kMapUserRuns);
        QCOMPARE(s.runs().first().subject, QStringLiteral("words 7"));
        s.answered(1, {QStringLiteral("u"), QStringLiteral("up"), 1, false, false, {}, {}}, 9);      // no longer kept
        for (int i = 0; i < 6000; ++i) {
            const QString user = QString::number(i);
            s.answered(7, {user, QStringLiteral("up"), 1, false, false, QString(500, QLatin1Char('p')), {}}, 9);
            s.addResults(7, user, 2);
        }
        const mx::MapRun r = s.runs().first();
        QCOMPARE(r.steps.size(), mx::kMapMaxSteps);
        QCOMPARE(r.answered, MapSearches::kMaxUsers);
        QCOMPARE(r.stepsLeftOut, MapSearches::kMaxUsers - mx::kMapMaxSteps);
        QCOMPARE(r.results, 12000);
        QVERIFY(r.steps.first().extra.value(gm::xProgram).toString().size() <= mx::kMapTextMax);
        QVERIFY(s.runs().last().steps.isEmpty());
    }

    void clearedAndStopped()
    {
        m_plugin->forgetMapRuns();
        QVERIFY(m_plugin->networkMap().runs.isEmpty());
        QCOMPARE(node(m_one).extra.value(gm::xFound).toInt(), 0);
        const qint64 queries = counter("in.query");
        m_plugin->stop();
        QVERIFY(m_plugin->networkMap().nodes.isEmpty());
        QCOMPARE(counter("in.query"), queries);      // sums since the start: a closed link takes nothing away
    }

    void cleanupTestCase() { m_plugin.reset(); }
};

QTEST_GUILESS_MAIN(TstGnutellaMap)
#include "tst_gnutella_map.moc"

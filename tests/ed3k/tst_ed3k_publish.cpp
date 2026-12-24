// SPDX-License-Identifier: GPL-3.0-or-later
// [small-611] <dataDir>/publish.dat: what the storing nodes still hold of a user's records is not stored again by
// the next start. One user, one index node, both on this computer in a named test network. Generated data only.
#include <QtNetwork/QUdpSocket>
#include <QtTest/QtTest>

#include "ed3k_test_util.h"
#include "mx/settings_keys.h"
#include "mx/simple_settings.h"

namespace {

quint16 freePort()
{
    QUdpSocket s;
    return s.bind(QHostAddress::LocalHost, 0) ? s.localPort() : 0;
}

// a profile that can be started again: the same data directory (identity, roots, publish.dat) and UDP port
struct Profile {
    QTemporaryDir dir;
    FakeLibrary lib;
    SimpleSettings s;
    std::unique_ptr<Ed3kPlugin> p;
    QList<SharedFile> files;
    QList<QByteArray> roots;
    QString dataDir() const { return dir.filePath("ed3k"); }
    QString state() const { return QDir(dataDir()).filePath("publish.dat"); }
    void add(const QString &name, const QByteArray &content)
    {
        files << lib.add(name, content);
        roots << knownTree(dataDir(), lib, files.last());   // known at the start: no first reading
    }
    void start(quint16 port, const Contact &index, const QList<SharedFile> &shared)
    {
        p.reset();
        s.setValue(keys::ed3k::Port, int(port));
        s.setValue(keys::ed3k::Router, false);
        s.setValue(keys::ed3k::IndexNode, false);
        s.setValue(keys::ed3k::SeedFromEd2k, false);
        p = std::make_unique<Ed3kPlugin>(nullptr, kNet);
        PluginContext c;
        c.library = &lib;
        c.settings = &s;
        c.profileDir = dir.path();
        c.dataDir = dataDir();
        c.clientName = "OctoMX";
        c.clientVersion = "test";
        p->init(c);
        p->setSharedFiles(shared);
        p->start();
        p->addServer(nodeLink(index), {});
    }
    Publisher *pub() const { return p->publisher(); }
    bool sourcesStored(const QList<QByteArray> &which) const
    {
        for (const QByteArray &r : which)
            if (!pub()->sourceRecord(r).stored) return false;
        return true;
    }
    bool allStored() const { return sourcesStored(rootsOf(files)) && pub()->keywordCount() > 0 && pub()->keywordsDue() == 0; }
    QList<QByteArray> rootsOf(const QList<SharedFile> &l) const
    {
        QList<QByteArray> out;
        for (const SharedFile &f : l)
            for (int i = 0; i < files.size(); ++i)
                if (files[i].path == f.path) out << roots.at(i);
        return out;
    }
};

struct Silent {                                                // a node that never answers (as in tst_ed3k_stop)
    QUdpSocket s;
    Contact c;
    Silent()
    {
        if (!s.bind(QHostAddress::LocalHost, 0)) qFatal("no port");
        c = {randomBytes(16), Endpoint::from(QHostAddress::LocalHost, s.localPort())};
    }
};

struct Clock {                                                 // Publisher::s_clockShift for one test
    ~Clock() { Publisher::s_clockShift = 0; }
};

}   // namespace

class TstEd3kPublish : public QObject {
    Q_OBJECT
    // the first start: every record stored, then the end (publish.dat written by the publisher's end)
    static bool firstRun(Profile &u, quint16 port, const IndexNode &index)
    {
        u.start(port, index.contact, u.files);
        if (!QTest::qWaitFor([&] { return u.allStored(); }, 60000)) return false;
        if (u.pub()->lookupsForTests() == 0) return false;
        u.p.reset();
        return QFileInfo::exists(u.state());
    }
    // nothing more begins in `ms` after the start's own lookups
    static bool quietFor(const Profile &u, int ms)
    {
        const int was = u.pub()->lookupsForTests(), sources = u.pub()->sourceLookupsForTests();
        QTest::qWait(ms);
        if (u.pub()->lookupsForTests() == was) return true;
        qWarning("lookups begun before the quiet time: %d (%d of sources), after it: %d (%d of sources)", was, sources,
                 u.pub()->lookupsForTests(), u.pub()->sourceLookupsForTests());
        return false;
    }
    // [ed3k-614d] a user behind a router whose records name two relays from the first store on: the publisher waits
    // (stopped, deaf to the node) until both are held, as when both reservations come in one moment
    static bool startWithTwoRelays(Profile &u, std::unique_ptr<IndexNode> (&nodes)[3])
    {
        u.start(freePort(), nodes[0]->contact, u.files);
        u.pub()->stop();
        QObject::disconnect(u.p->node(), &Node::addressChanged, u.pub(), &Publisher::addressChanged);
        u.p->node()->setClosedForTests(true);                  // behind a router: holds relays, names them
        for (int k = 1; k < 3; ++k) u.p->addServer(nodeLink(nodes[k]->contact), {});
        if (!QTest::qWaitFor([&] { return u.p->node()->relays().size() == 2; }, 60000)) return false;
        if (u.pub()->lookupsForTests() != 0) return false;      // no store before both
        QObject::connect(u.p->node(), &Node::addressChanged, u.pub(), &Publisher::addressChanged);
        u.pub()->addressChanged();
        u.pub()->start();
        return QTest::qWaitFor([&] { return u.allStored(); }, 60000);
    }
private slots:
    void cleanup()
    {
        Publisher::s_clockShift = 0;
        Publisher::s_tickMs = 1000;                            // [ed3k-614c-t] rows that tick faster
    }

    // a start with the same files, node and address: nothing the index node holds is stored again; later by a
    // clock: only what ended (sources live 5 h; keywords 24 h until 2026-12-20 00:00 UTC and 7 days from then,
    // stored again 2 h before their end). The rows follow the life that holds on the day the test runs: on
    // 2026-12-20 the rows "a day less 1 h later" and "a day later" still expected the keywords of the 24 h rule
    // and failed on every machine, while the program had switched as the specification says
    void restartStoresOnlyWhatEnded_data()
    {
        QTest::addColumn<int>("later");                        // seconds between the two starts (the clock moved)
        QTest::addColumn<bool>("sources");                     // the second start stores sources
        QTest::addColumn<bool>("keywords");                    // ... and keywords
        QTest::newRow("at once") << 0 << false << false;
        QTest::newRow("3 h later") << 3 * 3600 << false << false;
        QTest::newRow("4 h later") << 4 * 3600 << true << false;        // sources again 10 min before 4 h
        QTest::newRow("a day less 4 h later") << 20 * 3600 << true << false;   // the sources ended
        const int life = int(signedLifeAt(QDateTime::currentSecsSinceEpoch()));   // 24 h, or 7 days
        if (life > 24 * 3600) QTest::newRow("a day later") << 24 * 3600 << true << false;   // 7-day keywords: not yet
        QTest::newRow("the keywords' life less 1 h later") << life - 3600 << true << true;   // 2 h before their end
        QTest::newRow("the keywords' life later") << life << true << true;
        QTest::newRow("clock set back a day") << -24 * 3600 << true << true;   // written in the future: not there
    }
    void restartStoresOnlyWhatEnded()
    {
        QFETCH(int, later);
        QFETCH(bool, sources);
        QFETCH(bool, keywords);
        Clock clock;
        IndexNode index;
        Profile u;
        u.add("Quiet meadow sketches one.bin", randomBytes(3000));
        u.add("Quiet meadow sketches two.bin", randomBytes(4000));
        const quint16 port = freePort();
        QVERIFY(firstRun(u, port, index));
        Publisher::s_clockShift = later;
        u.start(port, index.contact, u.files);
        if (!sources)                                          // stored, and named our address (known by now)
            QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored(u.roots), 20000);
        else
            QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceLookupsForTests() > 0 && u.sourcesStored(u.roots), 30000);
        if (keywords) QTRY_VERIFY_WITH_TIMEOUT(u.pub()->lookupsForTests() > u.pub()->sourceLookupsForTests(), 30000);
        if (!keywords) QVERIFY(quietFor(u, 6000));             // (keyword parts: one a second, still going)
        QCOMPARE(u.pub()->sourceLookupsForTests() > 0, sources);
        QCOMPARE(u.pub()->lookupsForTests() > u.pub()->sourceLookupsForTests(), keywords);
        QVERIFY(u.pub()->keywordsDue() == 0 || keywords);
    }

    // another address (here another port): every source record names the old one and is stored again, the keyword
    // records do not name an address and stay
    void otherAddressStoresSources()
    {
        IndexNode index;
        Profile u;
        u.add("Harbour lights at dusk.bin", randomBytes(3000));
        u.add("Harbour lights at dawn.bin", randomBytes(5000));
        QVERIFY(firstRun(u, freePort(), index));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceLookupsForTests() > 0 && u.sourcesStored(u.roots), 30000);
        QVERIFY(quietFor(u, 6000));
        QCOMPARE(u.pub()->lookupsForTests(), u.pub()->sourceLookupsForTests());
        QCOMPARE(u.pub()->keywordsDue(), 0);
    }

    // [ed3k-614b] issue 63: the computer slept 6 h. The program's own clock stops in a sleep (Node::now(), monotonic),
    // the holders' clocks do not: a source lives 5 h there, so after the sleep every record has ended. Before, its next
    // store stayed 3 h 50 min after the last one on the stopped clock: the file showed "waiting for its turn" and was
    // on no node for hours. Now (ed3k-614c) the sleep is read off the clock that counts it, Kad::awakeNow(), and every
    // deadline comes that much sooner: the records are stored again at once
    void sleepStoresWhatEnded()
    {
        Clock clock;
        IndexNode index;
        Profile u;
        u.add("Lantern parade at night.bin", randomBytes(3000));
        u.add("Lantern parade at noon.bin", randomBytes(4000));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(quietFor(u, 3000));
        const int before = u.pub()->sourceLookupsForTests();
        Publisher::s_clockShift += 6 * 3600;                   // asleep: the wall clock ran on, the node clock not
        Kad::s_sleepForTests += 6 * 3600 * 1000;
        const auto awake = qScopeGuard([] { Kad::s_sleepForTests = 0; });
        QVERIFY(!u.sourcesStored(u.roots));                    // ended at the holders: not shown as stored
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceLookupsForTests() > before && u.sourcesStored(u.roots), 20000);
    }

    // [ed3k-614c] issue 63, Windows: there the program's clock runs on in a sleep (QueryPerformanceCounter), unlike
    // Linux. After 8 h asleep every renewal is overdue at once, the links are closed as unused for 8 h: every record
    // must be out again within minutes of the wake
    void wakeOnARunningClock()
    {
        Clock clock;
        IndexNode index;
        Profile u;
        u.add("Morning frost on glass.bin", randomBytes(3000));
        u.add("Morning frost on stone.bin", randomBytes(4000));
        const auto back = qScopeGuard([] {
            Node::s_nowShift = 0;
            Kad::s_sleepForTests = 0;
        });
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(quietFor(u, 3000));
        const int before = u.pub()->sourceLookupsForTests();
        Node::s_nowShift += 8 * 3600 * 1000;                   // every clock ran on: ours, the wall's, the awake one
        Publisher::s_clockShift += 8 * 3600;
        Kad::s_sleepForTests += 8 * 3600 * 1000;
        QVERIFY(!u.sourcesStored(u.roots));                    // ended at the holders
        QElapsedTimer t;
        t.start();
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceLookupsForTests() > before && u.sourcesStored(u.roots), 300000);
        qInfo("out again %lld ms after the wake", t.elapsed());
        QVERIFY(t.elapsed() < 120000);
    }

    // [ed3k-614b] issue 63: a file of a start whose first store has not begun says "spread over 4 hours" only until its
    // deadline in the spread; after it (here 5 h later, no node to store at) it waits for its turn. Before, it still said
    // "spread over 4 hours" 10 hours after the start, while the stores were behind
    void spreadOverWaitsForTurn()
    {
        Publisher::s_startSpread = 4 * 3600 * 1000;
        const auto back = qScopeGuard([] {
            Publisher::s_startSpread = 0;
            Node::s_nowShift = 0;
        });
        Profile u;
        for (int i = 0; i < 3; ++i) u.add(QString("Unhurried river %1.bin").arg(i), randomBytes(2000 + i));
        Silent nobody;                                         // no node takes a store
        u.start(freePort(), nobody.c, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceRecord(u.roots.last()).known, 20000);
        for (int k = 0; k < u.files.size(); ++k) {
            QVERIFY(u.pub()->sourceRecord(u.roots[k]).spread);
            if (u.pub()->sourceDueIn(u.roots[k]) > 5000)
                QCOMPARE(publishReasonName(u.p->publishInfo(u.files[k]).reason), publishReasonName(PublishReason::Ed3kFirstStores));
        }
        Node::s_nowShift += 5 * 3600 * 1000;
        for (int k = 0; k < u.files.size(); ++k) {
            QVERIFY(u.pub()->sourceRecord(u.roots[k]).spread);  // still not begun
            const PublishInfo i = u.p->publishInfo(u.files[k]);
            QCOMPARE(int(i.state), int(PublishState::Waiting));
            QCOMPARE(publishReasonName(i.reason), publishReasonName(PublishReason::Ed3kStoreQueue));
        }
    }

    // [ed3k-614b] issue 63: our address changes while a store runs (and the change is seen before its answer comes):
    // the record names the old address. It must end confirmed for the new one soon, not parked for 3 h 50 min with the
    // old one ("waiting for its turn", the address check already past)
    void addressChangeDuringStore()
    {
        IndexNode index;
        Profile u;
        u.add("Copper kettle song.bin", randomBytes(3000));
        bool changed = false;
        index.n->kad()->answerHookForTests = [&](const KadRequestMsg &m, KadAnswerMsg *) {
            if (changed || !m.store || m.kind != int(Kind::Source)) return;
            changed = true;                                    // the store is on its way: another address of ours
            Endpoint e = u.p->node()->ownEndpoint();
            e.port = quint16(e.port + 1);
            u.p->node()->adoptForTests(e);
            u.pub()->addressChanged();                         // seen (a tick) before the answer comes back
        };
        u.start(freePort(), index.contact, u.files);
        QVERIFY(QTest::qWaitFor([&] { return changed; }, 30000));
        QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored(u.roots), 20000);   // for the address we have now
        QVERIFY(u.pub()->sourceDueIn(u.roots.first()) > 3 * 3600 * 1000);
    }

    // [ed3k-614c] issue 63: our address after a first change (followed at once) changes 6 times, 3 min apart, then
    // holds. While it comes and goes no record is stored again; 10 min after the last change all are, once. Before,
    // the wait doubled at each change (10 min up to 4 h): stores during the changes, then none for hours
    void addressSettlesThenRestores()
    {
        IndexNode index;
        Profile u;
        u.add("Silver birch walk.bin", randomBytes(3000));
        u.add("Silver birch run.bin", randomBytes(4000));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(quietFor(u, 2000));
        Endpoint e = u.p->node()->ownEndpoint();
        const auto change = [&] {
            e.port = quint16(e.port + 1);
            u.p->node()->adoptForTests(e);
            u.pub()->addressChanged();
        };
        int before = u.pub()->sourceLookupsForTests();
        change();                                              // the first change of the run: at once
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceLookupsForTests() > before && u.sourcesStored(u.roots), 20000);
        QVERIFY(quietFor(u, 2000));
        before = u.pub()->sourceLookupsForTests();
        for (int k = 0; k < 6; ++k) {
            change();
            Node::s_nowShift += 3 * 60000;
            QTest::qWait(1500);
        }
        QCOMPARE(u.pub()->sourceLookupsForTests(), before);   // nothing while it comes and goes
        QVERIFY(!u.sourcesStored(u.roots));
        Node::s_nowShift += 8 * 60000;                         // held 11 min
        u.p->addServer(nodeLink(index.contact), {});           // [ed3k-614c-t] the link, closed after the jump, at once
        QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored(u.roots), 120000);
        QVERIFY(u.pub()->sourceLookupsForTests() <= before + int(u.roots.size()));   // once each (or together)
    }

    // [ed3k-614c] issue 63: A, then B for 3 min, then A again: the records that name A stand, none is stored again.
    // Before, the change to B set every record due 10 min after the last pass, and back at A they were stored anyway
    void backToAddressStoresNothing()
    {
        IndexNode index;
        Profile u;
        u.add("Tidal pool notes.bin", randomBytes(3000));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(quietFor(u, 2000));
        Endpoint a = u.p->node()->ownEndpoint();
        a.port = quint16(a.port + 1);
        Endpoint b = a;
        b.port = quint16(a.port + 1);
        int before = u.pub()->sourceLookupsForTests();
        u.p->node()->adoptForTests(a);                         // the first change of the run (at once): now A
        u.pub()->addressChanged();
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceLookupsForTests() > before && u.sourcesStored(u.roots), 20000);
        QVERIFY(quietFor(u, 2000));
        before = u.pub()->sourceLookupsForTests();
        Node::s_nowShift += 9 * 60000;
        u.p->node()->adoptForTests(b);
        u.pub()->addressChanged();
        QTest::qWait(1500);
        Node::s_nowShift += 3 * 60000;
        u.p->node()->adoptForTests(a);
        u.pub()->addressChanged();
        QVERIFY(u.sourcesStored(u.roots));                     // the records name A
        Node::s_nowShift += 15 * 60000;
        u.p->addServer(nodeLink(index.contact), {});           // [ed3k-614c-t] dialled again at once after the jump
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->kad()->canStore(), 120000);
        QTest::qWait(4000);
        QCOMPARE(u.pub()->sourceLookupsForTests(), before);
        QVERIFY(u.sourcesStored(u.roots));
    }

    // [ed3k-614c] an address that never holds 10 min: its records are still stored again 1 h after the first change
    // not yet followed (a guard: also so before, with the doubling)
    void flappingStoresWithinTheHour()
    {
        IndexNode index;
        Profile u;
        u.add("Weather vane log.bin", randomBytes(3000));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(quietFor(u, 2000));
        Endpoint e = u.p->node()->ownEndpoint();
        int before = u.pub()->sourceLookupsForTests();
        e.port = quint16(e.port + 1);
        u.p->node()->adoptForTests(e);
        u.pub()->addressChanged();
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceLookupsForTests() > before && u.sourcesStored(u.roots), 20000);
        before = u.pub()->sourceLookupsForTests();
        Publisher::s_tickMs = 200;                             // [ed3k-614c-t] 1.5 -> 0.6 s a step: ticks 5 times as often
        u.pub()->stop();
        u.pub()->start();
        bool stored = false;
        for (int k = 0; k < 13 && !stored; ++k) {              // every 5 min, 65 min long
            e.port = quint16(e.port + 1);
            u.p->node()->adoptForTests(e);
            u.pub()->addressChanged();
            Node::s_nowShift += 5 * 60000;
            stored = QTest::qWaitFor([&] { return u.pub()->sourceLookupsForTests() > before; }, 600);
        }
        QVERIFY(stored);
    }

    // [rev2 ed3k-614b] a laptop that sleeps 90 s at a time, many times: each wake is under the 2 min of clockJumped, but
    // together the wall clock runs 5.6 h ahead of ours. The records ended at the holders (5 h): stored again?
    void rev2ManySmallSleeps()
    {
        Clock clock;
        IndexNode index;
        Profile u;
        u.add("Quiet harbour at dawn.bin", randomBytes(3000));
        u.add("Quiet harbour at dusk.bin", randomBytes(3100));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(quietFor(u, 3000));
        const int before = u.pub()->sourceLookupsForTests();
        const auto awake = qScopeGuard([] { Kad::s_sleepForTests = 0; });
        // [ed3k-614c-t] the publisher ticks every 20 ms here, so the 225 wakes take 14 s, not 4 min; each still has
        // ticks of its own (60 ms each, 3 ticks), as a real wake has
        const auto ticks = [&u](int ms) {
            Publisher::s_tickMs = ms;
            u.pub()->stop();
            u.pub()->start();
        };
        ticks(20);
        for (int k = 0; k < 225; ++k) {                       // 225 x 90 s = 5 h 37 min, one tick or more between two
            Publisher::s_clockShift += 90;
            Kad::s_sleepForTests += 90 * 1000;
            QTest::qWait(60);
        }
        ticks(1000);                                           // ([ed3k-614d] the index link held: no dial needed)
        // [ed3k-614c-t] with the faster ticks the link to the index node is still up during the wakes, so the records
        // may be stored again before the last wake: ended at the holders, or stored again already
        const bool ended = !u.sourcesStored(u.roots) || u.pub()->sourceLookupsForTests() > before;
        const bool again = QTest::qWaitFor([&] { return u.pub()->sourceLookupsForTests() > before && u.sourcesStored(u.roots); }, 20000);
        qInfo("rev2: after 225 sleeps of 90 s: records ended %d; stored again within 20 s %d (source lookups %d); next store in %lld min",
              int(ended), int(again), u.pub()->sourceLookupsForTests() - before, u.pub()->sourceDueIn(u.roots.first()) / 60000);
        QVERIFY(ended);
        QVERIFY2(again, "ended at the holders and not stored again: small sleeps add up");
    }

    // [rev2 ed3k-614b] the wall clock set a day forward (no sleep, the holders still hold everything): what clockJumped
    // stores again, at what pace, and nothing twice
    void rev2DayForwardPace()
    {
        Clock clock;
        IndexNode index;
        Profile u;
        const int n = 8;                                       // [ed3k-614c-t] 30 -> 8: the same, in a third of the time
        for (int i = 0; i < n; ++i) u.add(QString("Paper boat %1.bin").arg(i), randomBytes(2000 + i));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 120000);
        QVERIFY(quietFor(u, 3000));
        const int s0 = u.pub()->sourceLookupsForTests(), l0 = u.pub()->lookupsForTests();
        Publisher::s_clockShift += 24 * 3600;
        QElapsedTimer t;
        t.start();
        QList<int> perSecond;
        int last = l0;
        while (t.elapsed() < 20000) {                          // [ed3k-614c-t] 70 -> 20 s: 8 files at 1 a second
            QTest::qWait(1000);
            const int now = u.pub()->lookupsForTests();
            perSecond << now - last;
            last = now;
            const bool still = perSecond.size() > 5 && perSecond.mid(perSecond.size() - 5) == QList<int>(5, 0);
            // [ed3k-614c-t] also when nothing began in the first 5 s: a store due begins within a tick
            if (still && (u.pub()->sourceLookupsForTests() - s0 >= n || u.pub()->lookupsForTests() == l0)) break;
        }
        int most = 0;
        for (int x : perSecond) most = qMax(most, x);
        const int sources = u.pub()->sourceLookupsForTests() - s0, all = u.pub()->lookupsForTests() - l0;
        QStringList ps;
        for (int x : perSecond) ps << QString::number(x);
        qInfo("rev2: a day forward: %d source and %d keyword lookups again for %d files; most begun in one second %d; most at a time %d; per second: %s",
              sources, all - sources, n, most, u.pub()->mostRunningForTests(), qPrintable(ps.join(QLatin1Char(' '))));
        {
            qint64 lo = LLONG_MAX, hi = 0;
            for (const QByteArray &r : u.roots) { lo = qMin(lo, u.pub()->sourceRecord(r).storedAt); hi = qMax(hi, u.pub()->sourceRecord(r).storedAt); }
            qInfo("rev2: storedAt now-lo %lld s, now-hi %lld s; stored %d", Publisher::unixNow() - lo, Publisher::unixNow() - hi, int(u.sourcesStored(u.roots)));
        }
        QVERIFY2(sources <= n, "a source record stored twice");
        QVERIFY(most <= 2);
        QVERIFY(u.pub()->mostRunningForTests() <= Publisher::kMaxLookups);
        QVERIFY(u.sourcesStored(u.roots));
    }

    // [rev2 ed3k-614b] our address flaps (A, B, A, B ...) every 15 min of our clock: where the records point and when they
    // are stored again; at the end it stays B: all stored for B soon, or parked behind a restore wait that only grew
    void rev2AddressFlaps()
    {
        IndexNode index;
        Profile u;
        u.add("Swinging lantern.bin", randomBytes(3000));
        u.add("Rolling barrel.bin", randomBytes(3100));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(quietFor(u, 3000));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        const Endpoint a = u.p->node()->ownEndpoint();
        Endpoint b = a;
        b.port = quint16(a.port + 1);
        const int s0 = u.pub()->sourceLookupsForTests();
        qint64 worst = 0;
        for (int k = 1; k <= 10; ++k) {                       // [ed3k-614c-t] 24 -> 10: the wait doubled to 4 h by the 6th
            Node::s_nowShift += 15 * 60 * 1000;
            u.p->node()->adoptForTests(k % 2 ? b : a);
            u.pub()->addressChanged();
            QTest::qWait(1500);                                // [ed3k-614c-t] 2.5 -> 1.5 s: a store begins within 1 s
            if (!u.sourcesStored(u.roots)) worst = qMax(worst, u.pub()->sourceDueIn(u.roots.first()));
            qInfo("rev2: change %d (to %s): stored for it %d, next store in %lld min, source lookups so far %d", k, k % 2 ? "B" : "A",
                  int(u.sourcesStored(u.roots)), u.pub()->sourceDueIn(u.roots.first()) / 60000, u.pub()->sourceLookupsForTests() - s0);
        }
        u.p->node()->adoptForTests(b);                         // stays B from here
        u.pub()->addressChanged();
        Node::s_nowShift += 15 * 60 * 1000;
        const bool stored = QTest::qWaitFor([&] { return u.sourcesStored(u.roots); }, 20000);
        qInfo("rev2: B for good: stored for it within 20 s %d; next store in %lld min; worst wait seen while not stored for the address of the moment %lld min",
              int(stored), u.pub()->sourceDueIn(u.roots.first()) / 60000, worst / 60000);
        QVERIFY2(stored, "a flapping address: the records name an old address, their next store hours away");
    }

    // [rev2 ed3k-614b] a flap of a few seconds (A, B, A) with records good for A: stored again needlessly?
    void rev2BriefFlap()
    {
        IndexNode index;
        Profile u;
        u.add("Brass bell.bin", randomBytes(3000));
        u.add("Iron gate.bin", randomBytes(3100));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(quietFor(u, 3000));
        const int s0 = u.pub()->sourceLookupsForTests();
        const Endpoint a = u.p->node()->ownEndpoint();
        Endpoint b = a;
        b.port = quint16(a.port + 1);
        u.p->node()->adoptForTests(b);
        u.pub()->addressChanged();
        u.p->node()->adoptForTests(a);
        u.pub()->addressChanged();
        QTest::qWait(4000);                                    // [ed3k-614c-t] 8 -> 4 s: a store begins within 1 s
        qInfo("rev2: A, B, A in a moment: %d source records stored again (of %d, all good for A)", u.pub()->sourceLookupsForTests() - s0, int(u.roots.size()));
        QCOMPARE(u.pub()->sourceLookupsForTests() - s0, 0);
    }

    // publish.dat damaged, cut, of another node or empty: not there, every record is stored again
    void unusableFileIsNotThere_data()
    {
        QTest::addColumn<QString>("how");
        for (const char *how : {"damaged", "cut", "another node", "empty", "kept"}) QTest::newRow(how) << how;
    }
    void unusableFileIsNotThere()
    {
        QFETCH(QString, how);
        IndexNode index;
        Profile u;
        u.add("Copper kettle recipes.bin", randomBytes(3000));
        const quint16 port = freePort();
        QVERIFY(firstRun(u, port, index));
        QFile f(u.state());
        QVERIFY(f.open(QIODevice::ReadOnly));
        QByteArray d = f.readAll();
        f.close();
        if (how == "damaged") d[d.size() / 2] = char(d[d.size() / 2] ^ 1);
        else if (how == "cut") d.chop(7);
        else if (how == "empty") d.clear();
        Profile other;                                         // the same file, another identity
        Profile &v = how == "another node" ? other : u;
        if (&v == &other) other.add("Copper kettle recipes.bin", u.lib.read(u.files[0].hashes, 0, u.files[0].size));
        QVERIFY(QDir().mkpath(v.dataDir()));
        QFile w(v.state());
        QVERIFY(w.open(QIODevice::WriteOnly));
        QCOMPARE(w.write(d), d.size());
        w.close();
        v.start(port, index.contact, v.files);
        if (how == "kept") {                                   // the control: unchanged, nothing again
            QTRY_VERIFY_WITH_TIMEOUT(v.sourcesStored(v.roots), 20000);
            QVERIFY(quietFor(v, 6000));
            QCOMPARE(v.pub()->lookupsForTests(), 0);
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(v.pub()->sourceLookupsForTests() > 0 && v.allStored(), 30000);
        QVERIFY(v.pub()->lookupsForTests() > v.pub()->sourceLookupsForTests());
    }

    // a file no longer shared (unshared, or its folder switched off for ed3k: the plugin gets the list without it,
    // NetworkManager::filesFor) loses its entry, before a start or while running, and is stored at once when it is
    // shared again; the other file keeps its store
    void unsharedLosesItsEntry_data()
    {
        QTest::addColumn<bool>("running");
        QTest::newRow("between two starts") << false;
        QTest::newRow("while running") << true;
    }
    void unsharedLosesItsEntry()
    {
        QFETCH(bool, running);
        IndexNode index;
        Profile u;
        u.add("Lantern festival notes.bin", randomBytes(3000));
        u.add("Origami crane folding.bin", randomBytes(4000));
        const quint16 port = freePort();
        QVERIFY(firstRun(u, port, index));
        const QList<SharedFile> one{u.files[0]};
        if (running) {
            u.start(port, index.contact, u.files);
            QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored(u.roots), 20000);
            u.p->setSharedFiles(one);
            QTRY_VERIFY_WITH_TIMEOUT(!u.pub()->sourceRecord(u.roots[1]).known, 10000);
        } else {
            u.start(port, index.contact, one);
            QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored({u.roots[0]}), 20000);
        }
        const qint64 kept = u.pub()->sourceRecord(u.roots[0]).storedAt;
        QVERIFY(quietFor(u, 3000));
        QCOMPARE(u.pub()->sourceLookupsForTests(), 0);
        u.p.reset();
        u.start(port, index.contact, u.files);                 // both again: the second is stored, the first not
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);        // (the second's own words too: their entries went)
        QVERIFY(u.pub()->lookupsForTests() > 1);
        QCOMPARE(u.pub()->sourceLookupsForTests(), 1);
        QCOMPARE(u.pub()->sourceRecord(u.roots[0]).storedAt, kept);
    }

    // the pace: at most kMaxLookups at a time, at most one begun a second, a source before a keyword that is due
    void paceOfAStart()
    {
        IndexNode index;
        Profile u;
        for (int i = 0; i < 12; ++i) u.add(QString("Pace sample %1 of the garden.bin").arg(i), randomBytes(2000 + i));
        Silent quiet[3];                                       // lookups that wait for nodes that do not answer
        u.start(freePort(), index.contact, u.files);
        for (Silent &s : quiet) u.p->node()->kad()->insertForTests(s.c);
        QElapsedTimer t;
        t.start();
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->lookupsForTests() >= 4, 30000);
        QVERIFY2(t.elapsed() >= 2500, qPrintable(QString::number(t.elapsed())));   // 4 begun: 3 s at least
        QVERIFY(u.pub()->mostRunningForTests() <= Publisher::kMaxLookups);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 120000);
        QVERIFY(u.pub()->mostRunningForTests() <= Publisher::kMaxLookups);
        QVERIFY(u.pub()->mostRunningForTests() >= 2);
    }

    // [ed3k-614c] issue 63: a user behind a router names two relays in its source records. One of them goes and
    // another is taken: the records still name one that works, so this is no other address (spec 10.4): nothing is
    // stored again. Before, every change of the list was another address and every record was stored again (with
    // 1,192 files and relays that come and go through a night: hours of "waiting for its turn")
    void relayChangeIsNoOtherAddress()
    {
        std::unique_ptr<IndexNode> nodes[3];
        for (auto &n : nodes) n = std::make_unique<IndexNode>();
        Profile u;
        u.add("Lighthouse keeper log.bin", randomBytes(3000));
        u.add("Lighthouse keeper map.bin", randomBytes(3100));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        // [ed3k-614d] both relays named from the first store on, so the case "two named, one goes" runs every time.
        // (Relays that come one after the other: the key names the first alone, and a second one that goes is no
        // change of anything named; when the first goes, see rev2BothRelaysGo.)
        QVERIFY(startWithTwoRelays(u, nodes));
        QVERIFY(quietFor(u, 3000));
        const QList<Contact> before = u.p->node()->relays();
        const int s0 = u.pub()->sourceLookupsForTests();
        qInfo("relays named: %d, both before the first store; the one that goes: the first of them", int(before.size()));
        int gone = -1;
        for (int k = 0; k < 3 && gone < 0; ++k)
            if (nodes[k]->contact.id == before.first().id) gone = k;
        QVERIFY(gone >= 0);
        nodes[gone].reset();
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->relays().size() == 2 && u.p->node()->relays() != before, 60000);
        QTest::qWait(3000);
        Node::s_nowShift += 11 * 60000;                        // past any pass a change of address would bring
        for (auto &n : nodes)
            if (n) u.p->addServer(nodeLink(n->contact), {});   // [ed3k-614c-t] at once after the jump
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->kad()->canStore(), 120000);
        QTest::qWait(5000);
        qInfo("relay changed: %d source records stored again (of %d)", u.pub()->sourceLookupsForTests() - s0, int(u.roots.size()));
        QCOMPARE(u.pub()->sourceLookupsForTests(), s0);
        QVERIFY(u.sourcesStored(u.roots));                     // still named for the address we have
    }

    // [ed3k-614d] the user's own index node (a kept node, Kad::m_kept) is its only link to the network, the table holds
    // fewer than 10: canStore() rests on that link. Before, the index node closed it after 30 s unused (Node::sweep there;
    // our side only touched it), and it was dialled again only with the seeds, 5 min to 6 h later: no store could go.
    // Now the index node keeps it 300 s (spec 11 "Keepalive")
    void keptIndexLinkHolds()
    {
        IndexNode index;
        Profile u;
        u.add("Signal tower ledger.bin", randomBytes(3000));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(u.p->node()->kad()->contacts() < 10);
        for (int k = 0; k < 10; ++k) {                         // 40 s unused, in steps of the test clock
            Node::s_nowShift += 4000;
            QTest::qWait(1100);
        }
        const bool linked = QTest::qWaitFor([&] { return u.p->node()->kad()->canStore(); }, 5000);
        qInfo("after 40 s unused: index node linked %d, sessions at the index node %d, contacts %d", int(linked),
              index.n->sessions(), u.p->node()->kad()->contacts());
        QVERIFY(linked);
    }

    // [ed3k-614d] spec 11 "Redial": the kept index node's link ended (here it was unused past the index node's 300 s): it is
    // dialled again 30 s later, with 0, 1 to 9 or 10 and more contacts, and a file shared meanwhile is stored. Before, it
    // came back with the seeds only: 5 min (an empty table, then 15 min doubling up to 6 h) or 30 min (contacts). Stores
    // wait for it only without contacts here: the test network stores with 1 contact (the plugin, a named network), so 3
    // contacts are what 10 are in the real one. With contacts the seeds' own rule (30 min) dials nobody
    void keptIndexLinkComesBack_data()
    {
        QTest::addColumn<int>("contacts");
        QTest::newRow("no contacts") << 0;
        QTest::newRow("3 contacts") << 3;
        QTest::newRow("10 contacts") << 10;
    }
    void keptIndexLinkComesBack()
    {
        QFETCH(int, contacts);
        IndexNode index;
        Profile u;
        u.add("Ferry timetable spring.bin", randomBytes(3000));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        Kad *kad = u.p->node()->kad();
        // 3 nodes that answer (contacts that fail are put back among the seeds, and that dials the seeds at once), or
        // 10 that never do
        std::unique_ptr<Node> live[3];
        Silent quiet[10];
        for (int i = 0; i < contacts; ++i) {
            if (contacts > 3) {
                kad->insertForTests(quiet[i].c);
                continue;
            }
            Node::Options o;
            o.network = kNet;
            o.agent = "contact";
            live[i] = std::make_unique<Node>(Identity::generate(), o);
            auto *sock = new QUdpSocket;
            QVERIFY(sock->bind(QHostAddress::LocalHost, 0));
            live[i]->start(sock);
            kad->insertForTests({live[i]->id(), live[i]->adopted()});
        }
        for (int k = 0; k < 5; ++k) {                          // the table's first lookups (5 s apart) over before:
            Node::s_nowShift += 6000;                          // one still running would ask the index node again
            kad->maintainForTests();
            QTest::qWait(400);
        }
        QTest::qWait(contacts > 3 ? 6000 : 1500);              // (asks of nodes that never answer end after 5 s)
        for (int k = 0; k < 12 && !kad->indexNodes().isEmpty(); ++k) {   // unused past 300 s: the index node closes it
            Node::s_nowShift += 30000;
            (void)QTest::qWaitFor([&] { return kad->indexNodes().isEmpty(); }, 1200);
        }
        QVERIFY(kad->indexNodes().isEmpty());
        const int seedDials = kad->seedDials();
        if (contacts == 0) {                                   // a file shared while no store can go: it waits
            QVERIFY(!kad->canStore());
            u.add("Ferry timetable autumn.bin", randomBytes(3100));
            u.p->setSharedFiles(u.files);
            QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceRecord(u.roots.last()).known, 10000);
            QVERIFY(!u.pub()->sourceRecord(u.roots.last()).stored);
        }
        qint64 shifted = 0;
        for (int k = 0; k < 4 && kad->indexNodes().isEmpty(); ++k) {   // the test clock 16 s on at a time
            Node::s_nowShift += 16000;
            shifted += 16000;
            kad->maintainForTests();
            (void)QTest::qWaitFor([&] { return !kad->indexNodes().isEmpty(); }, 1500);
        }
        qInfo("%d contacts: index node linked again %d, %lld s after it closed (test clock); seeds dialled %d", contacts,
              int(!kad->indexNodes().isEmpty()), shifted / 1000, kad->seedDials() - seedDials);
        QVERIFY(!kad->indexNodes().isEmpty());
        QVERIFY(kad->canStore());
        QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored(u.roots), 30000);
        if (contacts > 0) QCOMPARE(kad->seedDials(), seedDials);   // the seeds' rule (30 min) not touched
    }

    // [ed3k-614d] a kept index node that is gone (no answer) costs at most the stated dials: an hour of the test clock with
    // no other node, the redial (30 s doubling up to 10 min: 9 in the first hour) and the seeds' rejoin (5 min, then 15
    // and 30 min: 3) together
    void deadIndexNodeDials()
    {
        auto index = std::make_unique<IndexNode>();
        const QByteArray id = index->contact.id;
        Profile u;
        u.add("Abandoned lighthouse.bin", randomBytes(3000));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        u.start(freePort(), index->contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        Kad *kad = u.p->node()->kad();
        int dials = 0;
        kad->dialHookForTests = [&](const QByteArray &d) { dials += d == id; };
        index.reset();                                         // gone
        QTRY_VERIFY_WITH_TIMEOUT(kad->indexNodes().isEmpty(), 60000);
        QList<int> perTen;
        for (int k = 0; k < 360; ++k) {                        // 1 h in steps of 10 s
            Node::s_nowShift += 10000;
            kad->maintainForTests();
            QTest::qWait(15);
            if (k % 60 == 59) perTen << dials;
        }
        kad->dialHookForTests = nullptr;
        QStringList l;
        for (int x : perTen) l << QString::number(x);
        qInfo("a dead index node: %d dials in 1 h (by 10, 20, ... 60 min: %s)", dials, qPrintable(l.join(' ')));
        QVERIFY(dials >= 6);                                   // tried again, not left for 5 min to hours
        QVERIFY(dials <= 12);
        QVERIFY(perTen.last() - perTen[perTen.size() - 2] <= 2);   // the last 10 min: at the 10 min wait
    }

    // [rev2 ed3k-614c] (f) the address changes, then every store of the pass fails (the holders answer, none takes it):
    // a failed store waits 10 min (done()), or does dueOf() make it due again at once, every second? [ed3k-614d] it did:
    // 1 lookup a tick without end, each with the other records of the pass along, and those went along again in every
    // batch. The publisher ticks every 100 ms here: the 9 s watched are 90 ticks, the reviewer's 90 s. (Its row of 1,192
    // files is left out: 20 min to store them first, and under its bound of n + 8 lookups it passes either way.)
    void rev2FailedPass_data()
    {
        QTest::addColumn<int>("n");
        QTest::newRow("1 file") << 1;
        QTest::newRow("20 files") << 20;
    }
    void rev2FailedPass()
    {
        QFETCH(int, n);
        Publisher::s_tickMs = 100;
        IndexNode index;
        Profile u;
        for (int i = 0; i < n; ++i) u.add(QString("Tide table %1.bin").arg(i), randomBytes(1000 + i));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 120000);
        QVERIFY(quietFor(u, 1000));
        index.n->kad()->answerHookForTests = [](const KadRequestMsg &m, KadAnswerMsg *a) {
            if (m.store && m.kind == int(Kind::Source)) a->responsible = false;   // answers, takes nothing: not settled
        };
        const Endpoint a = u.p->node()->ownEndpoint();
        Endpoint b = a;
        b.port = quint16(a.port + 1);
        const int s0 = u.pub()->sourceLookupsForTests();
        u.p->node()->adoptForTests(b);
        u.pub()->addressChanged();
        QList<int> per10;
        int last = s0;
        for (int k = 0; k < 9; ++k) {                          // 9 x 10 ticks
            QTest::qWait(1000);
            const int now = u.pub()->sourceLookupsForTests();
            per10 << now - last;
            last = now;
        }
        QStringList p;
        for (int x : per10) p << QString::number(x);
        int failed = 0;
        for (const QByteArray &r : u.roots) failed += u.pub()->sourceRecord(r).failed;
        qInfo("rev2: %d files, every store failing after an address change: source lookups per 10 ticks: %s (%d in 90 ticks; %d marked failed; "
              "next store of the first in %lld s)", n, qPrintable(p.join(QLatin1Char(' '))), last - s0, failed,
              u.pub()->sourceDueIn(u.roots.first()) / 1000);
        QVERIFY2(last - s0 <= n + 8, "failed stores asked again at once, with no wait");
        QCOMPARE(failed, n);                                   // [ed3k-614d] the records along too: each a try of its own
        // [ed3k-614d] and so none of them has a lookup of its own in these 10 min (before: one each, with the rest along)
        if (n > 1) QVERIFY2(last - s0 <= 2, "the records along a failed store were sent again");
        QVERIFY(per10.last() == 0);                            // quiet: the next try 10 min later
    }

    // [rev2 ed3k-614c] (c) the gap between the two clocks jitters, or the awake clock runs slower than ours: the due times
    // must not creep sooner; they move only by what the awake clock gained over the most it was ahead before (the rule:
    // the largest gap seen). [ed3k-614d] the reviewer's check of the third phase expected 90 ms, but that phase stays below
    // the largest gap seen (the first phase lowered it by 600 ms): nothing moves. A fourth phase goes 240 ms above it.
    // Ticks every 20 ms here, a step every 30 ms (the rule counts the gap, not the ticks)
    void rev2GapJitter()
    {
        IndexNode index;
        Profile u;
        u.add("Weather vane.bin", randomBytes(3000));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QVERIFY(quietFor(u, 3000));
        const auto back = qScopeGuard([] { Kad::s_sleepForTests = 0; });
        Publisher::s_tickMs = 20;
        u.pub()->stop();
        u.pub()->start();
        const auto phase = [&](const char *what, const std::function<void(int)> &step, int ticks) {
            const qint64 d0 = u.pub()->sourceDueIn(u.roots.first());
            QElapsedTimer t;
            t.start();
            for (int k = 0; k < ticks; ++k) {
                step(k);
                QTest::qWait(30);
            }
            QTest::qWait(60);
            const qint64 d1 = u.pub()->sourceDueIn(u.roots.first());
            const qint64 sooner = (d0 - d1) - t.elapsed();
            qInfo("rev2: %s for %d steps: due %lld ms sooner than the time that passed", what, ticks, sooner);
            return sooner;
        };
        const qint64 slow = phase("awake clock 20 ms a step slower", [](int) { Kad::s_sleepForTests -= 20; }, 30);
        const qint64 jitter = phase("gap jitters +-9 ms", [](int k) { Kad::s_sleepForTests += (k % 2 ? -9 : 9); }, 30);
        const qint64 fast = phase("awake clock 3 ms a step faster (below the largest gap)", [](int) { Kad::s_sleepForTests += 3; }, 30);
        const qint64 above = phase("awake clock 25 ms a step faster (240 ms above it)", [](int) { Kad::s_sleepForTests += 25; }, 30);
        QVERIFY2(qAbs(slow) <= 30, "a slower awake clock moved the due times");
        QVERIFY2(jitter <= 40, "jitter crept the due times sooner");
        QVERIFY2(qAbs(fast) <= 30, "moved while the gap stayed below the largest seen");
        QVERIFY2(above >= 200 && above <= 280, "not moved by what the gap went above the largest seen");
    }

    // [rev2 ed3k-614c] the harness question of rev2ManySmallSleeps: no sleep, the lone index link idles; a file added
    // after 4 min: stored? canStore over the time printed. [ed3k-614d] the 4 min on the test clock (10 s a step); the index
    // node keeps the unused link 300 s, so it is still there (before, closed after 30 s and dialled again 5 min later)
    void rev2IdleLinkNewFile()
    {
        IndexNode index;
        Profile u;
        u.add("Anchor chain.bin", randomBytes(3000));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 30000);
        QStringList seen;
        for (int k = 0; k < 24; ++k) {                         // (our Kad ticks with the test clock: it touches the link)
            Node::s_nowShift += 10000;
            u.p->node()->kad()->maintainForTests();
            QTest::qWait(300);
            seen << QString("%1").arg(int(u.p->node()->kad()->canStore()));
        }
        u.add("Anchor rope.bin", randomBytes(3100));
        u.p->setSharedFiles(u.files);
        QElapsedTimer t;
        t.start();
        const bool stored = QTest::qWaitFor([&] { return u.sourcesStored(u.roots); }, 30000);
        qInfo("rev2: canStore every 10 s while idle: %s; the new file stored %d after %lld s", qPrintable(seen.join(QLatin1Char(' '))),
              int(stored), t.elapsed() / 1000);
        QVERIFY(stored);
    }

    // [rev2 ed3k-614d] a record that was due goes along in the batch of another store whose answers do not come (the
    // holder holds them: the batch ends by its 10 s timeout). Meanwhile the next tick gives that record its own lookup,
    // which stores it. Then the batch ends: is the stored record marked failed and parked 10 min?
    void rev2BatchOverAfterOwnStore()
    {
        IndexNode index;
        Profile u;
        u.add("Harbour crane one.bin", randomBytes(3000));
        u.add("Harbour crane two.bin", randomBytes(3100));
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.allStored(), 60000);
        QVERIFY(quietFor(u, 2000));
        int held = 0;
        index.n->holdForTests = [&](int type, const QByteArray &body) {
            KadRequestMsg m;
            if (type != int(Msg::KadRequest) || !m.parse(body) || !m.store || m.kind != int(Kind::Source) || m.store->also.isEmpty())
                return false;
            ++held;
            return true;                                       // a batch: not answered
        };
        const Endpoint a = u.p->node()->ownEndpoint();
        Endpoint b = a;
        b.port = quint16(a.port + 1);
        const int s0 = u.pub()->sourceLookupsForTests();
        u.p->node()->adoptForTests(b);
        u.pub()->addressChanged();                             // both due at once (the first pass of the run)
        const bool ownStored = QTest::qWaitFor([&] { return u.pub()->sourceLookupsForTests() - s0 >= 2 && u.sourcesStored(u.roots); }, 8000);
        QStringList before;
        for (const QByteArray &r : u.roots) before << QString("stored %1 failed %2").arg(int(u.pub()->sourceRecord(r).stored)).arg(int(u.pub()->sourceRecord(r).failed));
        QTest::qWait(12000);                                   // the held batch ends by its timeout
        int failed = 0, stored = 0;
        QStringList after;
        for (const QByteArray &r : u.roots) {
            const auto rec = u.pub()->sourceRecord(r);
            failed += rec.failed;
            stored += rec.stored;
            after << QString("stored %1 failed %2 due in %3 s").arg(int(rec.stored)).arg(int(rec.failed)).arg(u.pub()->sourceDueIn(r) / 1000);
        }
        index.n->holdForTests = nullptr;
        qInfo("rev2: own lookups stored both %d (%d source lookups, %d batches held); before the batch ended: %s; after: %s",
              int(ownStored), u.pub()->sourceLookupsForTests() - s0, held, qPrintable(before.join(", ")), qPrintable(after.join(", ")));
        QVERIFY(ownStored);
        QVERIFY(held >= 1);
        QVERIFY2(failed == 0, "a record its own lookup stored was marked failed by a batch that ended later");
        QCOMPARE(stored, int(u.roots.size()));
    }

    // [rev2 ed3k-614c] (a) every relay the records name goes: another address (spec 10.4). The records stand about 10 min
    // (the first pass of the run was made: the address must hold), then one pass names the new relays. [ed3k-614d] both
    // relays named from the first store on (startWithTwoRelays); after the jumps of the test clock the links are dialled
    // at once
    void rev2BothRelaysGo()
    {
        std::unique_ptr<IndexNode> nodes[3];
        for (auto &n : nodes) n = std::make_unique<IndexNode>();
        Profile u;
        u.add("Lighthouse keeper log.bin", randomBytes(3000));
        u.add("Lighthouse keeper map.bin", randomBytes(3100));
        const auto back = qScopeGuard([] { Node::s_nowShift = 0; });
        QVERIFY(startWithTwoRelays(u, nodes));
        QVERIFY(quietFor(u, 3000));
        const QList<Contact> before = u.p->node()->relays();
        // a first change of the run (a pass at once), so that the next one waits for the address to hold
        Endpoint e = u.p->node()->ownEndpoint();
        e.port = quint16(e.port + 1);
        u.p->node()->adoptForTests(e);
        u.pub()->addressChanged();
        QTRY_VERIFY_WITH_TIMEOUT(u.sourcesStored(u.roots), 30000);
        QVERIFY(quietFor(u, 3000));
        for (const Contact &c : before)                        // both named relays go
            for (auto &n : nodes)
                if (n && n->contact.id == c.id) n.reset();
        const auto hasNamed = [&] {
            for (const Contact &c : u.p->node()->relays())
                for (const Contact &n : before) if (c.id == n.id) return true;
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(!u.p->node()->relays().isEmpty() && !hasNamed(), 60000);
        QTest::qWait(3000);
        const bool storedNow = u.sourcesStored(u.roots);
        const qint64 dueIn = u.pub()->sourceDueIn(u.roots.first());
        const int s1 = u.pub()->sourceLookupsForTests();
        Node::s_nowShift += 11 * 60000;
        for (auto &n : nodes)
            if (n) u.p->addServer(nodeLink(n->contact), {});   // at once after the jump
        QTRY_VERIFY_WITH_TIMEOUT(u.p->node()->kad()->canStore(), 120000);
        const bool stored = QTest::qWaitFor([&] { return u.sourcesStored(u.roots); }, 30000);
        qInfo("rev2: both named relays gone: stored for the new address at once %d, next store in %lld s; 11 min later stored %d (%d source lookups)",
              int(storedNow), dueIn / 1000, int(stored), u.pub()->sourceLookupsForTests() - s1);
        QVERIFY(!storedNow);                                   // another address: not shown as stored for it
        QVERIFY(dueIn > 8 * 60000 && dueIn <= 10 * 60000 + 5000);   // the address must hold 10 min
        QVERIFY(stored);
        QVERIFY(u.pub()->sourceLookupsForTests() - s1 <= int(u.roots.size()));   // one pass
    }

    // [ed3k-614c] issue 63: lookups that wait for nodes that do not answer (5 s each) run side by side, more than 3:
    // with 3 at a time, files whose lookups are slow were stored at 3 / (time of a lookup), and a library of 1,192
    // files with lookups of 60 s could not be held at all (690 at most)
    void slowLookupsSideBySide()
    {
        IndexNode index;
        Profile u;
        for (int i = 0; i < 12; ++i) u.add(QString("Slow ferry crossing %1.bin").arg(i), randomBytes(2000 + i));   // [ed3k-614c-t] 24 -> 12
        Silent quiet[3];                                       // [ed3k-614c-t] 8 -> 3: lookups of 5 s, not 25
        u.start(freePort(), index.contact, u.files);
        for (Silent &s : quiet) u.p->node()->kad()->insertForTests(s.c);
        QElapsedTimer t;
        t.start();
        QList<QPair<qint64, int>> seen;                        // lookups begun by then, every 100 ms
        int most = 0;                                          // the most begun within one second
        while (!u.allStored() && t.elapsed() < 180000) {
            seen << qMakePair(t.elapsed(), u.pub()->lookupsForTests());
            for (const auto &e : std::as_const(seen))
                if (seen.last().first - e.first <= 1000) most = qMax(most, seen.last().second - e.second);
            QTest::qWait(100);
        }
        QVERIFY(u.allStored());
        qInfo("12 files with slow lookups stored in %lld ms, at most %d lookups at a time, at most %d begun in a second",
              t.elapsed(), u.pub()->mostRunningForTests(), most);
        QVERIFY(most <= 2);                                    // one a second (a tick late or early: two)
        QVERIFY(u.pub()->mostRunningForTests() > 3);
        QVERIFY(u.pub()->mostRunningForTests() <= Publisher::kMaxLookups);
    }

    // the first start of few files: spread 20 s a file (25 files: 500 s), 4 h from 720 files on (10.4)
    void spreadOfAFirstStart_data()
    {
        QTest::addColumn<int>("files");
        QTest::addColumn<qint64>("window");
        QTest::newRow("1") << 1 << qint64(20);
        QTest::newRow("25") << 25 << qint64(500);
        QTest::newRow("800") << 800 << qint64(4 * 3600);
    }
    void spreadOfAFirstStart()
    {
        QFETCH(int, files);
        QFETCH(qint64, window);
        Publisher::s_startSpread = 4 * 3600 * 1000;
        const auto back = qScopeGuard([] { Publisher::s_startSpread = 0; });
        Profile u;
        for (int i = 0; i < files; ++i) u.add(QString("spread %1.bin").arg(i), randomBytes(100 + i));
        IndexNode index;
        u.start(freePort(), index.contact, u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceRecord(u.roots.last()).known, 20000);
        qint64 most = 0;
        for (const QByteArray &r : std::as_const(u.roots)) {
            const Publisher::SourceRecord s = u.pub()->sourceRecord(r);
            if (s.storedAt) continue;                          // already stored (out of turn, `also`)
            QVERIFY(s.spread);
            most = qMax(most, u.pub()->sourceDueIn(r));
        }
        QVERIFY2(most <= window * 1000, qPrintable(QString::number(most)));
        if (files >= 25) QVERIFY2(most > window * 1000 / 2, qPrintable(QString::number(most)));
    }

    // [net-612] a store that failed (here: its only node is full and says BUSY) is not "waiting for its turn": its own reason,
    // with the next try as `due`
    void failedStoreSaysSo()
    {
        Profile u;
        u.add("busy store.bin", randomBytes(5000));
        IndexNode index;
        index.n->kad()->answerHookForTests = [](const KadRequestMsg &m, KadAnswerMsg *a) {
            if (m.store && m.kind == int(Kind::Source)) a->results = {quint64(BusyResult)};   // full: no store taken
        };
        u.start(freePort(), index.contact, u.files);
        QVERIFY2(QTest::qWaitFor([&] { return u.pub()->lookupsForTests() > 0; }, 30000), "no store begun");
        QVERIFY(QTest::qWaitFor([&] { return u.pub()->sourceDueIn(u.roots.first()) > 5 * 60 * 1000; }, 60000));
        const PublishInfo i = u.p->publishInfo(u.files.first());
        QCOMPARE(int(i.state), int(PublishState::Waiting));
        QCOMPARE(publishReasonName(i.reason), publishReasonName(PublishReason::Ed3kStoreFailed));
        QVERIFY(i.due.isValid());
        QVERIFY(qAbs(QDateTime::currentDateTime().secsTo(i.due) - 600) < 30);   // tried again in 10 min
    }

    // [net-612] issue 61: the files of a large library whose trees are read late in a start take first deadlines within
    // the start's 4 h too; before, the window of 4 h began when each tree was read (3 h 50 min after the start: up to
    // 7 h 50 min). Here the library gives its 1,000 files 3 h 50 min after the start
    void spreadEndsWithTheStart()
    {
        Publisher::s_startSpread = 4 * 3600 * 1000;
        const auto back = qScopeGuard([] {
            Publisher::s_startSpread = 0;
            Node::s_nowShift = 0;
        });
        Profile u;
        for (int i = 0; i < 1000; ++i) u.add(QString("late reading %1.bin").arg(i), randomBytes(100 + i % 50));
        IndexNode index;
        u.start(freePort(), index.contact, {});
        Node::s_nowShift += (3 * 60 + 50) * 60 * 1000;
        u.p->setSharedFiles(u.files);
        QTRY_VERIFY_WITH_TIMEOUT(u.pub()->sourceRecord(u.roots.last()).known, 20000);
        qint64 most = 0;
        int waiting = 0;
        for (const QByteArray &r : std::as_const(u.roots)) {
            const Publisher::SourceRecord s = u.pub()->sourceRecord(r);
            if (s.storedAt) continue;                          // stored already (out of turn, `also`)
            QVERIFY(s.spread);
            ++waiting;
            most = qMax(most, u.pub()->sourceDueIn(r));
        }
        qInfo("not stored yet: %d, the last due in %lld s", waiting, most / 1000);
        QVERIFY2(most <= 10 * 60 * 1000, qPrintable(QString::number(most / 1000)));
    }
};

QTEST_MAIN(TstEd3kPublish)
#include "tst_ed3k_publish.moc"

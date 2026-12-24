// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] The reader of the networks' maps (src/core/map_hub.h): read only while watched and running, told only when
// something changed, a slow network less often, and the counters of the last hour.
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>

#include "core/map_hub.h"

using namespace mx;

namespace {
struct Net1 {
    bool running = true;
    int reads = 0, sleepMs = 0;
    QList<bool> watched;
    NetworkMap map;
    QList<MapCounter> counters;
    MapHub::Source source()
    {
        return {[this] { return running; }, [this](bool on) { watched << on; },
                [this] { ++reads; if (sleepMs) QTest::qSleep(sleepMs); return map; }, [this] { return counters; }};
    }
};
MapNode node(const char *id)
{
    MapNode n;
    n.id = QLatin1String(id);
    return n;
}
}

class TstMapHub : public QObject {
    Q_OBJECT
private slots:
    void readsOnlyWhatIsWatched()
    {
        Net1 a, b;
        a.map.nodes << node("x");
        MapHub hub;
        hub.addSource(Net::Kad, a.source());
        hub.addSource(Net::ED2K, b.source());
        QCOMPARE(hub.maps(), (QList<Net>{Net::Kad, Net::ED2K}));
        hub.tick();
        QCOMPARE(a.reads + b.reads, 0);
        QSignalSpy spy(&hub, &MapHub::changed);
        hub.watch({Net::Kad, Net::Web});                 // Web has no map
        QCOMPARE(a.reads, 1);                            // at once, not after a second
        QCOMPARE(b.reads, 0);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(hub.map(Net::Kad).nodes.size(), 1);
        QCOMPARE(hub.map(Net::Kad).net, Net::Kad);
        hub.tick();
        QCOMPARE(a.reads, 2);
        QCOMPARE(spy.count(), 1);                        // nothing changed: nobody is told
        a.map.nodes[0].state = 3;
        hub.tick();
        QCOMPARE(spy.count(), 2);
        hub.watch({Net::ED2K});
        QCOMPARE(a.watched, (QList<bool>{true, false}));
        QCOMPARE(b.watched, QList<bool>{true});
        const int before = a.reads;
        hub.tick();
        hub.readNow(Net::Kad);                           // its answer comes after the tab was left
        QCOMPARE(a.reads, before);
        hub.readNow(Net::ED2K);
        QCOMPARE(b.reads, 3);
    }

    void aNetworkThatIsOffHasAnEmptyMap()
    {
        Net1 a;
        a.map.nodes << node("x");
        MapHub hub;
        hub.addSource(Net::Kad, a.source());
        hub.watch({Net::Kad});
        a.running = false;
        const int before = a.reads;
        QSignalSpy spy(&hub, &MapHub::changed);
        hub.tick();
        QCOMPARE(a.reads, before);
        QCOMPARE(spy.count(), 1);
        QVERIFY(hub.map(Net::Kad).nodes.isEmpty());
    }

    void aSlowNetworkIsReadLessOften()
    {
        Net1 a;
        a.sleepMs = MapHub::kSlowMs + 15;
        MapHub hub;
        hub.addSource(Net::Kad, a.source());
        hub.watch({Net::Kad});
        QCOMPARE(a.reads, 1);
        for (int i = 0; i < 2 * MapHub::kSlowEvery; ++i) hub.tick();
        QCOMPARE(a.reads, 3);
    }

    void history()
    {
        Net1 a;
        MapHub hub;
        hub.addSource(Net::Kad, a.source());
        const auto count = [&](qint64 level, qint64 sum) {
            a.counters = {{QStringLiteral("contacts"), level, true}, {QStringLiteral("asked"), sum, false}};
        };
        count(5, 100);
        hub.noteCounters(1000);
        count(7, 130);
        hub.noteCounters(11000);
        a.running = false;
        hub.noteCounters(21000);
        a.running = true;
        count(6, 4);                                     // the network started again: its sums begin at 0
        hub.noteCounters(31000);
        count(6, 9);
        hub.noteCounters(41000);
        MapHistory h = hub.history(Net::Kad);
        QCOMPARE(h.from, 1000);
        QCOMPARE(h.values.value(QStringLiteral("contacts")), (QList<qint64>{5, 7, -1, 6, 6}));
        QCOMPARE(h.values.value(QStringLiteral("asked")), (QList<qint64>{0, 30, -1, 0, 5}));
        a.counters << MapCounter{QStringLiteral("late"), 1, true};
        for (int i = 0; i < MapHub::kHistory; ++i) hub.noteCounters(51000 + i * 10000);
        h = hub.history(Net::Kad);
        for (const QList<qint64> &v : std::as_const(h.values)) QCOMPARE(v.size(), MapHub::kHistory);
        QCOMPARE(h.from, 51000);
        QCOMPARE(hub.history(Net::Web).values.size(), 0);
    }

    void textsFromOutside()
    {
        QCOMPARE(mapText(QStringLiteral(" a\nb\u202Ec ")), QStringLiteral("abc"));
        QCOMPARE(mapText(QString(5000, QLatin1Char('x'))).size(), kMapTextMax);
    }
};

QTEST_GUILESS_MAIN(TstMapHub)
#include "tst_map_hub.moc"

// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "Gnutella" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"

#include <QtCore/QRandomGenerator>

#include "mx/maps/gnutella_map.h"
#include "mx/ui_text.h"

namespace mx::mock {

using namespace mx::gnutmap;

namespace {
// the links of mock_data.cpp, and one that brought answers and was closed since
const QString kFirst = QStringLiteral("192.0.2.44:6346"), kSecond = QStringLiteral("192.0.2.91:6346"),
              kNew = QStringLiteral("198.51.100.200:6346"), kGone = QStringLiteral("203.0.113.37:6346");

MapNode link(const QString &id, const QString &program, Link state, bool tls, qint64 since, int ping, qint64 in, qint64 out, int messagesIn, int messagesOut)
{
    MapNode n;
    n.id = n.address = id;
    n.kind = int(Kind::Ultrapeer);
    n.state = int(state);
    n.name = program;
    n.transport = tls ? QStringLiteral("tls") : QStringLiteral("tcp");
    n.since = since;
    n.answerMs = ping;
    n.extra = {{xBytesIn, in}, {xBytesOut, out}, {xMessagesIn, messagesIn}, {xMessagesOut, messagesOut}, {xDeflate, state == Link::Linked},
               {xTable, int(state == Link::Linked ? Table::Current : Table::NotSent)}, {xNoQueries, false}, {xPushProxy, false}, {xFound, 0}};
    return n;
}

NetworkMap demoMap(qint64 now)
{
    NetworkMap m;
    m.net = Net::Gnutella;
    m.nodes << link(kFirst, QStringLiteral("gtk-gnutella/1.2.2 (2022-02-25; GTK2; Linux x86_64)"), Link::Linked, true, now - 8040 * 1000, 38, 4299161, 217088, 9120, 611)
            << link(kSecond, QStringLiteral("WireShare/6.0.2"), Link::Linked, false, now - 720 * 1000, 121, 317440, 31744, 803, 94)
            << link(kNew, QString(), Link::Connecting, false, 0, -1, 0, 0, 0, 0);

    QRandomGenerator rng(6346);
    MapRun r;
    r.id = QStringLiteral("1");
    r.subject = QStringLiteral("creative commons");
    r.started = now - 95 * 1000;
    r.ended = now - 21 * 1000;
    r.asked = 3;
    const char *const programs[] = {"LimeWire", "gtk-gnutella", "WireShare", "Shareaza", "OctoMX"};
    const int perHop[] = {2, 11, 19, 24, 13, 5};       // by hops, 0: the ultrapeer itself
    for (int hops = 0; hops < 6; ++hops)
        for (int i = 0; i < perHop[hops]; ++i) {
            MapStep s;
            s.node = QStringLiteral("%1%2").arg(rng.generate64(), 16, 16, QLatin1Char('0')).arg(rng.generate64(), 16, 16, QLatin1Char('0')).toUpper();
            const int via = hops == 0 ? i * 60 : int(rng.bounded(100));
            s.from = via < 55 ? kFirst : via < 85 ? kSecond : kGone;
            const bool firewalled = hops > 0 && rng.bounded(100) < 35, busy = rng.bounded(100) < 12;
            s.state = int(busy ? Answer::Busy : firewalled ? Answer::Firewalled : Answer::Direct);
            s.answered = r.started + 400 + hops * 700 + rng.bounded(6000);
            s.results = 1 + int(rng.bounded(4)) * int(rng.bounded(5));
            s.extra = {{xHops, hops}, {xProgram, QString::fromLatin1(programs[rng.bounded(5)])}, {xFirewalled, firewalled},
                       {xAddress, firewalled ? QString() : QStringLiteral("198.51.100.%1:%2").arg(1 + rng.bounded(190)).arg(6346 + rng.bounded(900))}};
            r.results += s.results;
            r.steps << s;
        }
    r.answered = int(r.steps.size());
    for (MapNode &n : m.nodes) {
        int found = 0;
        for (const MapStep &s : std::as_const(r.steps)) found += s.from == n.id ? 1 : 0;
        n.extra[xFound] = found;
    }
    m.runs << r;

    QByteArray cells(kCells, '\0');
    constexpr int kUsed = 1214;
    for (int i = 0; i < kUsed; ++i) {
        const int at = int(rng.bounded(kCells));
        cells[at] = char(cells.at(at) + 1);
    }
    m.figures = {{figSlots, 65536}, {figSlotsUsed, kUsed}, {figCells, cells}, {figFiles, 187}, {figKnown, 1412}, {figWanted, 3}, {figFirewalled, false}};
    return m;
}

MapHistory demoHistory(qint64 now)
{
    MapHistory h;
    constexpr int kValues = 360;
    h.from = now - qint64(kValues) * h.stepMs;
    const struct { QLatin1String name; int in, out; } perMinute[] = {
        {kMessageNames[Query], 412, 3}, {kMessageNames[QueryHit], 38, 6}, {kMessageNames[Push], 4, 1},
        {kMessageNames[PingPong], 83, 15}, {kMessageNames[SearchTable], 0, 2}, {kMessageNames[Other], 11, 7}};
    QRandomGenerator rng(1214);
    for (const auto &k : perMinute)
        for (const bool in : {true, false}) {
            QList<qint64> v;
            const int each = in ? k.in : k.out;
            for (int i = 0; i < kValues; ++i) v << (each + int(rng.bounded(6))) / 6;
            h.values.insert((in ? QLatin1String("in.") : QLatin1String("out.")) + QString(k.name), v);
        }
    return h;
}

ServerEntry remembered(const QString &address, const QString &program, int ok, int failed, const QString &last)
{
    ServerEntry e;
    e.net = Net::Gnutella;
    e.id = e.address = address;
    e.name = program;
    e.state = ConnState::Disconnected;
    e.description = MX_TT("%1, last connected %2").arg(MX_TT("%1 / %2").arg(MX_TN("%n ok", "%n ok", ok)).arg(MX_TN("%n failed", "%n failed", failed, "connections"))).user(last);
    e.ownDescription = true;
    return e;
}
} // namespace

DemoNetwork demoGnutella()
{
    DemoNetwork d;
    d.map = demoMap;
    d.history = demoHistory;
    d.servers = {remembered(kGone, QStringLiteral("gtk-gnutella/1.2.3"), 21, 2, QStringLiteral("2026-12-20 18:02")),
                 remembered(QStringLiteral("192.0.2.253:6346"), QStringLiteral("gtk-gnutella/1.2.2"), 36, 5, QStringLiteral("2026-12-20 15:40")),
                 remembered(QStringLiteral("198.51.100.171:6346"), QStringLiteral("WireShare/6.0.2"), 17, 9, QStringLiteral("2026-12-19 21:13")),
                 remembered(QStringLiteral("203.0.113.90:21117"), QStringLiteral("gtk-gnutella/1.2.3"), 4, 1, QStringLiteral("2026-12-18 09:27"))};
    return d;
}

} // namespace mx::mock

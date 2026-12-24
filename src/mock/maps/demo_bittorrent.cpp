// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "BitTorrent" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24, 2001:db8::/32), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"

#include <QtCore/QRandomGenerator>

#include <algorithm>
#include <cmath>

#include "mx/maps/bittorrent_map.h"

namespace mx::mock {

namespace {
const QString kV4 = QStringLiteral("192.0.2.17:6881"), kV6 = QStringLiteral("[2001:db8:17::2]:6881");
const QString kAdded = QStringLiteral("198.51.100.24:6881");   // a node the user added that is in the table
constexpr int kStoredTorrents = 5;

QByteArray randomId(QRandomGenerator &g)
{
    QByteArray b(20, '\0');
    for (char &c : b) c = char(g.generate());
    return b;
}

// an ID that shares exactly `bits` bits with `own`
QByteArray idNear(const QByteArray &own, int bits, QRandomGenerator &g)
{
    QByteArray id = randomId(g);
    for (int i = 0; i <= bits; ++i) {
        const char mask = char(0x80 >> (i % 8));
        const char want = i < bits ? char(own.at(i / 8) & mask) : char(~own.at(i / 8) & mask);
        id[i / 8] = char((id.at(i / 8) & ~mask) | want);
    }
    return id;
}

QByteArray distance8(const QByteArray &a, const QByteArray &b)
{
    QByteArray d(8, '\0');
    for (int i = 0; i < 8; ++i) d[i] = char(a.at(i) ^ b.at(i));
    return d;
}

QVariantMap addTable(NetworkMap &m, QRandomGenerator &g, qint64 now, const QString &key, bool ipv6, const QByteArray &own, const QList<int> &inUse)
{
    static const char *nets[] = {"192.0.2", "198.51.100", "203.0.113"};
    QVariantList use, spare;
    int number = 0;
    for (int bucket = 0; bucket < inUse.size(); ++bucket) {
        use << inUse.at(bucket);
        spare << (bucket < 4 ? 8 : int(g.bounded(9)) * (bucket < 16) + int(g.bounded(2)));
        for (int i = 0; i < inUse.at(bucket); ++i, ++number) {
            MapNode n;
            n.kind = btmap::DhtNode;
            n.address = ipv6 ? QStringLiteral("[2001:db8:%1::%2]:%3").arg(16 + number, 0, 16).arg(1 + g.bounded(200), 0, 16).arg(1025 + g.bounded(60000))
                             : QStringLiteral("%1.%2:%3").arg(QLatin1String(nets[number % 3])).arg(1 + number / 3 % 254).arg(number % 4 ? 1025 + int(g.bounded(60000)) : 6881);
            if (!ipv6 && number == 40) n.address = kAdded;
            n.id = n.address;
            const QByteArray id = idNear(own, bucket, g);
            n.place = distance8(id, own);
            n.transport = QStringLiteral("udp");
            n.since = now - (g.bounded(100) < 78 ? 1000 * qint64(900 + g.bounded(5400)) : 1000 * qint64(g.bounded(880)));
            n.extra = {{btmap::kTable, key}, {btmap::kNodeId, id}};
            m.nodes << n;
        }
    }
    return {{btmap::kKey, key}, {btmap::kIpv6, ipv6}, {btmap::kOwnId, own}, {btmap::kInUse, use}, {btmap::kSpare, spare}, {btmap::kRunning, 0}};
}

NetworkMap demoMap(qint64 now)
{
    NetworkMap m;
    m.net = Net::BitTorrent;
    QRandomGenerator g(20261224);
    const QByteArray own4 = randomId(g), own6 = randomId(g);
    // 412 nodes, as the state of the network says
    QVariantMap v4 = addTable(m, g, now, kV4, false, own4, {126, 63, 32, 15, 7, 6, 8, 6, 8, 6, 7, 6, 7, 6, 8, 8, 6, 6, 4, 1});
    QVariantMap v6 = addTable(m, g, now, kV6, true, own6, {38, 19, 9, 5, 3, 1, 1});
    std::stable_sort(m.nodes.begin(), m.nodes.end(), [](const MapNode &a, const MapNode &b) { return a.place < b.place; });
    QVariantMap lookups;
    struct Demo { const char *name; int kind, secs, waiting, answers, timeouts, left; bool ipv6; };
    static const Demo runs[] = {
        {"Sintel (2010) 1080p", btmap::FindPeers, 2, 3, 41, 6, 12, false},
        {"ubuntu-26.10-desktop-amd64.iso", btmap::FindPeers, 4, 2, 28, 3, 5, false},
        {"Tears of Steel", btmap::FindPeers, 5, 5, 7, 1, 38, false},
        {"", btmap::Refresh, 9, 1, 15, 0, 2, false},
        {"Sintel (2010) 1080p", btmap::FindPeers, 2, 4, 11, 2, 9, true},
    };
    for (const Demo &d : runs) {
        MapRun r;
        r.kind = d.kind;
        r.subject = QString::fromLatin1(d.name);
        const QByteArray own = d.ipv6 ? own6 : own4;
        r.target = d.kind == btmap::Refresh ? idNear(own, 14, g) : randomId(g);
        r.started = now - d.secs * 1000;
        r.asked = d.waiting + d.answers + d.timeouts;
        r.answered = d.answers;
        r.id = QStringLiteral("%1 %2").arg(d.ipv6 ? kV6 : kV4, QString::fromLatin1(r.target.toHex()));
        lookups.insert(r.id, QVariantMap{{btmap::kTable, d.ipv6 ? kV6 : kV4}, {btmap::kWaiting, d.waiting}, {btmap::kTimeouts, d.timeouts}, {btmap::kLeft, d.left}});
        QVariantMap &t = d.ipv6 ? v6 : v4;
        t[btmap::kRunning] = t.value(btmap::kRunning).toInt() + 1;
        m.runs << r;
    }
    m.figures = {{btmap::kTables, QVariantList{v4, v6}}, {btmap::kLookups, lookups}, {btmap::kStored, kStoredTorrents}};
    return m;
}

MapHistory demoHistory(qint64 now)
{
    MapHistory h;
    constexpr int kSteps = 360;
    h.from = now - qint64(kSteps - 1) * h.stepMs;
    QRandomGenerator g(6881);
    // messages in 10 seconds: a height, how much it sways, how much it jumps
    auto line = [&](const QString &name, double base, double sway, double jump) {
        QList<qint64> v;
        const double phase = g.bounded(6.28);
        for (int i = 0; i < kSteps; ++i)
            v << qMax<qint64>(0, qRound64(base + sway * std::sin(i / 41.0 + phase) + jump * (g.bounded(2.0) - 1.0)));
        h.values.insert(name, v);
    };
    line(btmap::kFindPeersIn, 74, 14, 9);
    line(btmap::kFindNodeIn, 46, 9, 7);
    line(btmap::kAnnounceIn, 9, 3, 3);
    line(btmap::kPingIn, 21, 5, 5);
    line(btmap::kFindPeersOut, 48, 10, 9);
    line(btmap::kAnnounceOut, 8, 2, 3);
    line(btmap::kPingOut, 14, 3, 4);
    for (int i = 200; i < 212; ++i) h.values[btmap::kFindPeersOut][i] += (212 - i) * 9;   // torrents that were started
    h.values.insert(btmap::kNodes, QList<qint64>(kSteps, 412));
    h.values.insert(btmap::kStoredLevel, QList<qint64>(kSteps, kStoredTorrents));
    return h;
}

ServerEntry added(const QString &address, const QString &name)
{
    ServerEntry e;
    e.net = Net::BitTorrent;
    e.id = e.address = address;
    e.name = name;
    e.state = ConnState::Connected;
    e.isStatic = true;
    return e;
}
}

DemoNetwork demoBittorrent()
{
    DemoNetwork d;
    d.servers = {added(kAdded, kAdded.section(QLatin1Char(':'), 0, 0)),
                 added(QStringLiteral("udp://tracker.example.org:6969/announce"), QStringLiteral("tracker.example.org"))};
    d.map = demoMap;
    d.history = demoHistory;
    return d;
}

} // namespace mx::mock

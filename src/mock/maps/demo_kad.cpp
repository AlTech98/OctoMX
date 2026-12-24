// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "Kad" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"

#include "mx/maps/kad_map.h"
#include "mx/ui_text.h"

#include <QtCore/QtEndian>
#include <algorithm>
#include <random>

namespace mx::mock {

namespace {
namespace km = mx::kadmap;

constexpr qint64 kMinute = 60 * 1000, kHour = 60 * kMinute;

struct Dice {                                  // the same numbers on every system (std::uniform_* may differ)
    std::mt19937 gen;
    explicit Dice(quint32 seed) : gen(seed) {}
    int below(int n) { return int(gen() % quint32(n)); }
    bool chance(int percent) { return below(100) < percent; }
};

constexpr int kHosts = 747;                    // different ones, up to .249: the bootstrap nodes are above
QString address(int i)
{
    static const char *const nets[] = {"192.0.2.", "198.51.100.", "203.0.113."};
    const int port = i % 5 ? 4672 : 10000 + (i * 7919) % 50000;
    return QLatin1String(nets[i % 3]) + QStringLiteral("%1:%2").arg(1 + i / 3 % 254).arg(port);
}

QList<int> shuffled(Dice &d, int n)
{
    QList<int> l(n);
    for (int i = 0; i < n; ++i) l[i] = i;
    for (int i = n - 1; i > 0; --i) l.swapItemsAt(i, d.below(i + 1));
    return l;
}

QByteArray place(quint32 a, quint32 b)
{
    QByteArray p(8, '\0');
    qToBigEndian(a, p.data());
    qToBigEndian(b, p.data() + 4);
    return p;
}

// a table as a network of some 420,000 users gives it: below level 4 only the five zones next to us split
void addTable(NetworkMap &m, qint64 now)
{
    Dice d(20261224);
    const quint32 own[4] = {0x5BA9C1E7u, 0x20D4F38Au, 0x91B60C55u, 0x7E13AA02u};
    const QList<int> hosts = shuffled(d, kHosts);
    QList<km::Zone> zones;
    const auto leaf = [&](int level, int index, int room) {
        km::Zone z;
        z.level = level;
        z.prefix = quint32(index) << (32 - level);
        z.nextLookup = index < 5 || level < 4 ? now + (1 + d.below(59)) * kMinute : 0;
        QList<MapNode> in;
        const int count = qMin(10, room - d.below(3));
        for (int i = 0; i < count; ++i) {
            const quint32 a = z.prefix | quint32(d.gen() >> level), b = quint32(d.gen());
            MapNode n;
            n.id = n.address = address(hosts.at(int(m.nodes.size() + in.size())));
            const int dice = d.below(100);
            n.state = dice < 48 ? km::Over2Hours : dice < 64 ? km::Over1Hour : dice < 82 ? km::Under1Hour : dice < 94 ? km::NotChecked : km::NoAnswer;
            const qint64 age = n.state == km::Over2Hours ? 2 * kHour + d.below(300) * kMinute
                             : n.state == km::Over1Hour  ? kHour + d.below(60) * kMinute : (1 + d.below(58)) * kMinute;
            n.since = now - age;
            n.heard = n.state <= km::Under1Hour ? now - qMin<qint64>(age, d.below(100) * kMinute) : 0;
            n.transport = QStringLiteral("udp");
            n.place = place(a, b);
            const QString id = QStringLiteral("%1%2%3%4").arg(own[0] ^ a, 8, 16, QLatin1Char('0')).arg(own[1] ^ b, 8, 16, QLatin1Char('0'))
                                   .arg(quint32(d.gen()), 8, 16, QLatin1Char('0')).arg(quint32(d.gen()), 8, 16, QLatin1Char('0'));
            n.extra = {{km::kId, id}, {km::kVersion, d.chance(70) ? 9 : 8}, {km::kTcpPort, 4662}, {km::kVerified, n.state != km::NotChecked}};
            ++z.contacts[n.state];
            in << n;
        }
        std::sort(in.begin(), in.end(), [](const MapNode &x, const MapNode &y) { return x.place < y.place; });
        m.nodes << in;
        zones << z;
    };
    for (int i = 0; i < 10; ++i) leaf(15, i, 4 + d.below(8));
    for (int level = 14; level >= 5; --level)
        for (int i = 5; i < 10; ++i) leaf(level, i, level > 12 ? 9 : 12);
    for (int i = 5; i < 16; ++i) leaf(4, i, 12);
    m.figures.insert(km::kZones, km::zonesToVariant(zones));
}

struct Plan {
    int kind;
    const char *subject;
    int asks;            // nodes it asks
    int found;           // results of a node at most; 0 = none
    qint64 startedAgo;
    qint64 took;         // 0: still running
};

MapRun lookup(const Plan &w, int number, qint64 now)
{
    Dice d(quint32(4000 + number));
    MapRun r;
    r.id = QString::number(number);
    r.kind = w.kind;
    r.subject = QString::fromUtf8(w.subject);
    r.target = QByteArray(16, char(number));
    r.started = now - w.startedAgo;
    r.ended = w.took ? r.started + w.took : 0;
    r.results = w.kind == km::LookAround || w.kind == km::LookAroundSelf || w.kind == km::FirewallTest ? -1 : 0;
    const QList<int> hosts = shuffled(d, kHosts);
    const auto add = [&](const QString &from, int bits, qint64 at) {
        MapStep s;
        s.node = address(hosts.at(int(r.steps.size())));
        s.from = from;
        s.heardOf = at;
        const int b = qBound(0, bits, 16 + d.below(4));     // nobody is closer in a network of this size
        const quint32 high = (0x80000000u | quint32(d.gen() >> 1)) >> b, low = quint32(d.gen());
        s.place = place(high, low);
        s.extra.insert(km::kVersion, d.chance(70) ? 9 : 8);
        r.steps << s;
    };
    const auto bitsOf = [](const MapStep &s) { return int(qCountLeadingZeroBits(qFromBigEndian<quint32>(s.place.constData()))); };
    for (int i = 0; i < 3; ++i) add(QString(), 4 + d.below(3), r.started);
    // always the closest one nobody asked, spread over the time it takes
    const qint64 until = w.took ? r.ended : now;
    const int pause = int(qMin<qint64>((until - r.started) * 9 / 5 / w.asks, 3000));
    qint64 at = r.started;
    while (r.asked < w.asks) {
        int next = -1;
        for (int i = 0; i < r.steps.size(); ++i)
            if (!r.steps.at(i).asked && (next < 0 || r.steps.at(i).place < r.steps.at(next).place)) next = i;
        if (next < 0) break;
        MapStep &s = r.steps[next];
        if (r.asked >= 3) at = qMax(s.heardOf, at + d.below(pause));
        if (at >= until) break;
        s.asked = at;
        ++r.asked;
        s.state = w.took || now - s.asked > km::kSilentMs ? km::Silent : km::Asked;
        if (d.chance(17)) {
            continue;
        }
        const qint64 answered = s.asked + 60 + d.below(340);
        if (answered >= until) continue;       // still waited for
        s.answered = answered;
        s.state = km::Answered;
        ++r.answered;
        const int bits = bitsOf(s);
        if (r.results >= 0 && bits >= 8) {
            s.extra.insert(km::kReached, s.answered + 400);
            if (d.chance(70)) {
                s.results = 1 + d.below(w.found);
                s.state = km::GaveResults;
                r.results += s.results;
            }
        }
        const QString from = s.node;
        const qint64 when = s.answered;
        for (int k = 1 + d.below(3); k > 0; --k) add(from, bits + d.below(4) - (d.chance(50) ? d.below(6) : 0), when);
        if (r.asked < 5) add(from, bits + 2 + d.below(3), when);
    }
    return r;
}

NetworkMap makeMap(qint64 now)
{
    NetworkMap m;
    addTable(m, now);
    const Plan plans[] = {
        {km::Search, "sintel", 46, 47, 16 * 1000, 0},
        {km::FindSources, "Elephants Dream.avi", 21, 2, 19 * 1000, 0},
        {km::PublishFile, "Big Buck Bunny.mkv", 18, 1, 31 * 1000, 0},
        {km::PublishWord, "blender", 26, 1, 44 * 1000, 0},
        {km::LookAround, "", 1, 0, 58 * 1000, 45 * 1000},
        {km::PublishWord, "linux", 24, 1, 3 * kMinute, 71 * 1000},
        {km::LookAroundSelf, "", 14, 0, 6 * kMinute, 22 * 1000},
        {km::Search, "tears of steel", 38, 30, 25 * kMinute, 46 * 1000},
    };
    int number = 1208;
    for (const Plan &p : plans) m.runs << lookup(p, number--, now);
    m.figures.insert(km::kUsers, 418000);
    m.figures.insert(km::kStored, 940);
    m.figures.insert(km::kLookups, 4);
    m.figures.insert(km::kReachBits, 8);
    return m;
}
} // namespace

DemoNetwork demoKad()
{
    DemoNetwork d;
    for (const char *host : {"203.0.113.250:4672", "kad.example.org:4672"}) {
        ServerEntry e;
        e.net = Net::Kad;
        e.id = e.address = QLatin1String(host);
        e.name = MX_TR("Bootstrap node");
        e.isStatic = true;
        e.state = ConnState::Disconnected;
        d.servers << e;
    }
    d.map = [](qint64 now) {
        static qint64 madeFor = -1;            // asked several times a second, and made of 600 contacts
        static NetworkMap made;
        if (madeFor != now) {
            made = makeMap(now);
            madeFor = now;
        }
        return made;
    };
    return d;
}

} // namespace mx::mock

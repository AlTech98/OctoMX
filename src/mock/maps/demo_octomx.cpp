// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "OctoMX" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"

#include "mock/mock_data.h"
#include "mx/maps/octomx_map.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QRandomGenerator>

#include <cmath>

namespace mx::mock {

namespace om = mx::octomxmap;

namespace {
struct Link { const char *name, *address, *transport; bool inbound; int files, minutes; };
// the two seeds are rows of mock_data.cpp too: their id is the one there
const Link kLinks[] = {
    {"seed1", "seed1.octomx.example:6699", "tcp", false, 0, 1210},       {"seed2", "seed2.octomx.example:6699", "tcp", false, 0, 822},
    {"mapleleaf_12018", "203.0.113.146:6699", "udp", false, 1584, 822},  {"pixelcat_00030", "192.0.2.107:6699", "tcp", false, 153, 500},
    {"redfox_53221", "", "relay", false, 39, 63},                        {"quietriver_32892", "192.0.2.139:51123", "tcp", true, 512, 311},
    {"fernhollow_63739", "192.0.2.211:40118", "udp", true, 26, 211},     {"tinkerbox_26836", "192.0.2.232:49920", "tcp", true, 44, 79},
    {"moonwalker_40162", "192.0.2.236:50212", "tcp", true, 8, 361},      {"quietriver_14704", "198.51.100.45:61044", "tcp", true, 218, 131},
    {"marmotwanderer_20391", "198.51.100.102:6699", "tcp", true, 1226, 178}, {"radiohut_15470", "192.0.2.32:58810", "tcp", true, 3, 776},
    {"bluenote_13148", "203.0.113.77:49501", "udp", true, 670, 45},      {"driftwood_59762", "", "relay", true, 402, 12},
    {"copperkettle_71903", "198.51.100.19:52300", "tcp", true, 91, 240}, {"owlish_30081", "203.0.113.9:50077", "tcp", true, 0, 5},
    {"sundial_44120", "192.0.2.88:49188", "tcp", true, 2310, 940},
};
const char *const kStems[] = {"driftwood", "pixelcat", "radiohut", "mapleleaf", "lanternfish", "oddsocks", "papercrane", "tumbleweed", "greenkite", "saltmarsh"};
const char *const kLines[] = {"DSL", "Cable", "FTTH", "VDSL", "4G", "Unknown"};

QByteArray hashOf(const QString &name) { return QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256); }
// a link's id is that of the other node; the two seeds have the id mock_data.cpp gives them
QString linkId(const Link &l)
{
    const QString name = QString::fromLatin1(l.name);
    return name.startsWith(QLatin1String("seed")) ? QString::fromLatin1(l.address) : QString::fromLatin1(hashOf(QStringLiteral("node ") + name).toHex());
}
const QString kNewPeer = QStringLiteral("3f9a11c2");

MapNode userNode(const QString &name, int files, qint64 now, QRandomGenerator &rng)
{
    MapNode n;
    n.kind = om::User;
    n.name = name;
    n.size = files;
    n.place = hashOf(name).left(8);
    n.extra.insert(QLatin1String(om::kUser), user(Net::Overlay, name).id);
    n.extra.insert(QLatin1String(om::kProgram), QStringLiteral("OctoMX 6.%1").arg(10 + rng.bounded(4)));
    n.extra.insert(QLatin1String(om::kLine), QString::fromLatin1(kLines[rng.bounded(int(std::size(kLines)))]));
    n.extra.insert(QLatin1String(om::kOnline), now - (5 + rng.bounded(1500)) * qint64(60000));
    return n;
}

NetworkMap octomxMap(qint64 now)
{
    NetworkMap m;
    QRandomGenerator rng(0x0C70);
    m.figures = {{QLatin1String(om::kYou), QStringLiteral("moonwalk_40162")}, {QLatin1String(om::kFiles), 1284}, {QLatin1String(om::kHidden), false}};
    const QString hotLink = QStringLiteral("marmotwanderer_20391");   // on the demo's Hotlist, like helping_holly_88120; Wobbly_77777 is ignored there
    // who carries the two relayed links, and the five links through which the others are heard
    const QString carriers[] = {linkId(kLinks[2]), linkId(kLinks[16])}, bringers[] = {linkId(kLinks[2]), linkId(kLinks[3]), linkId(kLinks[5]), linkId(kLinks[10]), linkId(kLinks[16])};
    for (const Link &l : kLinks) {
        MapNode n = userNode(QString::fromLatin1(l.name), l.files, now, rng);
        n.id = linkId(l);
        n.state = om::Linked;
        n.address = QString::fromLatin1(l.address);
        n.transport = QString::fromLatin1(l.transport);
        n.inbound = l.inbound;
        if (n.transport == QLatin1String("relay")) n.via = carriers[l.inbound ? 1 : 0];
        n.since = now - l.minutes * qint64(60000);
        n.heard = now - rng.bounded(4) * 1000;
        n.extra.insert(QLatin1String(om::kOnline), n.since - rng.bounded(90) * qint64(60000));
        if (n.name == hotLink) n.extra.insert(QLatin1String(om::kHotlist), true);
        m.nodes << n;
    }
    MapNode fresh;                                       // its hello has not come
    fresh.id = QString::fromLatin1(hashOf(kNewPeer).toHex());
    fresh.kind = om::Connecting;
    fresh.state = om::Waiting;
    fresh.address = QStringLiteral("203.0.113.201:50931");
    fresh.transport = QStringLiteral("tcp");
    fresh.inbound = true;
    fresh.since = fresh.heard = now - 1000;
    fresh.place = hashOf(kNewPeer).left(8);
    m.nodes << fresh;
    for (int i = 0; i < 34; ++i) {
        const QString name = i == 0 ? QStringLiteral("helping_holly_88120")
                           : i == 7 ? QStringLiteral("Wobbly_77777")
                                    : QStringLiteral("%1_%2").arg(QString::fromLatin1(kStems[i % int(std::size(kStems))])).arg(rng.bounded(100000), 5, 10, QLatin1Char('0'));
        MapNode n = userNode(name, i == 0 ? 412 : int(std::pow(10.0, rng.bounded(3.6))) - 1, now, rng);
        n.id = QStringLiteral("user:") + name;
        n.state = om::Known;
        const char *nets[] = {"192.0.2", "198.51.100", "203.0.113"};
        n.address = QStringLiteral("%1.%2:6699").arg(QString::fromLatin1(nets[i % 3])).arg(10 + rng.bounded(240));
        n.heard = now - rng.bounded(60) * 1000;
        if (i % 9 != 8) {                                // of some it is not known: the link that brought them is gone
            n.via = bringers[quint8(n.place.at(0)) % 5];
            n.extra.insert(QLatin1String(om::kViaHeard), n.heard - (i % 4 == 3 ? 60000 : 0));
        }
        if (i == 0) n.extra.insert(QLatin1String(om::kHotlist), true);
        if (i == 7) n.extra.insert(QLatin1String(om::kIgnored), true);
        m.nodes << n;
    }
    for (const ChatRoomInfo &r : rooms()) {              // those of the Chat page; the name there ends with "_<number>"
        MapNode n;
        n.id = QStringLiteral("room:") + r.id;
        n.kind = om::Room;
        n.state = r.id == helpRoomName() || r.id == bigRoomName() ? om::Joined : om::NotJoined;
        n.name = r.name.section(QLatin1Char('_'), 0, 0);
        n.size = r.users;
        n.extra.insert(QLatin1String(om::kTopic), r.topic);
        m.nodes << n;
    }
    return m;
}

MapHistory octomxHistory(qint64 now)
{
    MapHistory h;
    h.from = now - 360 * qint64(h.stepMs);
    QRandomGenerator rng(0x0C71);
    // per 10 seconds, received and sent, in tenths
    const int mean[om::MessageKinds][2] = {{86, 2}, {38, 3}, {196, 14}, {103, 5}, {15, 2}, {28, 1}};
    for (int k = 0; k < om::MessageKinds; ++k)
        for (int sent = 0; sent < 2; ++sent) {
            QList<qint64> v;
            for (int i = 0; i < 360; ++i) {
                const double want = mean[k][sent] / 10.0 * (1.0 + 0.35 * std::sin(i / 37.0 + k));
                v << qint64(want + rng.generateDouble() * (want < 2 ? 1.0 : want * 0.4));
            }
            h.values.insert(om::counterName(k, sent == 1, false), v);
        }
    return h;
}
} // namespace

DemoNetwork demoOctomx()
{
    DemoNetwork d;
    for (const Link &l : kLinks) {                       // the links are servers as well, so Disconnect works on them
        ServerEntry e;
        e.net = Net::Overlay;
        e.id = linkId(l);
        if (e.id == QLatin1String(l.address)) continue;
        e.name = QString::fromLatin1(l.name);
        e.address = QString::fromLatin1(l.address);
        e.files = l.files;
        e.state = ConnState::Connected;
        d.servers << e;
    }
    ServerEntry fresh;
    fresh.net = Net::Overlay;
    fresh.id = QString::fromLatin1(hashOf(kNewPeer).toHex());
    fresh.name = QStringLiteral("OctoMX peer %1").arg(kNewPeer);
    fresh.address = QStringLiteral("203.0.113.201:50931");
    fresh.state = ConnState::Connecting;
    ServerEntry boot;                                    // added by the user, not linked now
    boot.net = Net::Overlay;
    boot.id = boot.address = QStringLiteral("198.51.100.240:6699");
    boot.name = QStringLiteral("Bootstrap peer");
    boot.state = ConnState::Disconnected;
    boot.isStatic = true;
    d.servers << fresh << boot;
    d.map = octomxMap;
    d.history = octomxHistory;
    return d;
}

} // namespace mx::mock

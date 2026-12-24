// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "Rats" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"

#include <QtCore/QCryptographicHash>

#include "mx/maps/rats_map.h"
#include "mx/typed_text.h"
#include "mx/ui_text.h"

namespace mx::mock {

namespace {

struct Peer {
    const char *address, *program, *transport;
    bool inbound;
    qint64 torrents, files;
    int averageMs, lastMs;       // -1: gave nothing
    int fresh, repeated;
    int minutes;                 // linked for
};
constexpr int kSearchedMin = 4;  // the search was so many minutes ago; who is linked for less was not asked

const Peer kPeers[] = {
    {"198.51.100.52:4444", "Rats Search 2.0.31", "udp", true, 1431530, 20041420, 1958, 2210, 33, 34, 239},
    {"198.51.100.110:4444", "Rats Search 2.0.31", "tcp", true, 1400079, 12600711, 583, 512, 19, 45, 198},
    {"203.0.113.63:4444", "Rats Search 2.0.31", "udp", false, 1550215, 21703010, 318, 340, 15, 52, 133},
    {"198.51.100.247:26036", "Rats Search 2.0.31", "tcp", true, 29075, 465200, 204, 188, 8, 3, 47},
    {"192.0.2.94:43743", "Rats Search 2.0.27", "tcp", true, 27242, 435872, 456, 470, 8, 0, 31},
    {"203.0.113.21:4444", "Rats Search 2.0.31", "udp", true, 88410, 1237740, 731, 802, 7, 17, 304},
    {"192.0.2.98:4444", "Rats Search 2.0.31", "udp", true, 17973, 269595, 134, 141, 7, 4, 88},
    {"203.0.113.178:51840", "Rats Search 2.0.31", "tcp", false, 40122, 601830, 1012, 940, 7, 2, 17},
    {"203.0.113.135:49448", "Rats Search 2.0.31", "udp", false, 18094, 271410, 2097, 2480, 7, 1, 141},
    {"198.51.100.9:4444", "Rats Search 2.0.30", "tcp", false, 9210, 119730, 612, 655, 6, 3, 72},
    {"192.0.2.201:4444", "Rats Search 2.0.31", "tcp", true, 52804, 739256, 902, 870, 5, 9, 260},
    {"", "Rats Search 2.0.31", "relay", false, 21660, 303240, 1420, 1377, 5, 9, 52},
    {"203.0.113.88:36110", "Rats Search 2.0.31", "udp", false, 3044, 36528, 266, 280, 3, 3, 12},
    {"203.0.113.16:4444", "Rats Search 2.0.31", "tcp", false, 667873, 5342984, 1312, 1190, 0, 19, 99},
    {"", "Rats Search 2.0.31", "relay", false, 7636, 61088, 397, 420, 0, 3, 176},
    {"192.0.2.25:4444", "Rats Search 2.0.31", "udp", false, 92967, 743736, -1, -1, 0, 0, 28},
    {"198.51.100.140:4444", "Rats Search 2.0.31", "tcp", true, 1890244, 24573172, 3350, -1, 0, 0, 64},
    {"192.0.2.166:40112", "", "tcp", true, -1, -1, -1, -1, 0, 0, 1},
};

QString idOf(int i)
{
    return QString::fromLatin1(QCryptographicHash::hash("OctoMX demo rats 1123 peer " + QByteArray::number(i), QCryptographicHash::Sha256).toHex());
}

int stateOf(const Peer &p)
{
    return p.minutes < kSearchedMin ? ratsmap::NotAsked
         : p.fresh > 0              ? ratsmap::GaveResults
         : p.repeated > 0           ? ratsmap::NothingNew
                                    : ratsmap::GaveNothing;
}

NetworkMap ratsMap(qint64 now)
{
    NetworkMap map;
    MapRun run;
    run.id = QStringLiteral("1-1");
    run.subject = QStringLiteral("open movie");
    run.started = now - kSearchedMin * 60000;
    run.ended = run.started + 21300;
    int i = 0;
    for (const Peer &p : kPeers) {
        MapNode n;
        n.id = idOf(i++);
        n.kind = ratsmap::Peer;
        n.state = stateOf(p);
        n.name = QString::fromLatin1(p.program);
        n.address = QString::fromLatin1(p.address);
        n.transport = QString::fromLatin1(p.transport);
        n.inbound = p.inbound;
        n.since = now - p.minutes * 60000;
        n.answerMs = p.averageMs;
        n.size = p.torrents;
        n.place = QByteArray::fromHex(n.id.left(16).toLatin1());
        if (p.files >= 0) n.extra.insert(ratsmap::kFiles, p.files);
        n.extra.insert(ratsmap::kGotInfo, p.torrents >= 0);
        if (p.fresh > 0) n.extra.insert(ratsmap::kNew, p.fresh);
        if (p.repeated > 0) n.extra.insert(ratsmap::kRepeated, p.repeated);
        map.nodes << n;
        if (n.state == ratsmap::NotAsked) continue;
        MapStep s;
        s.node = n.id;
        s.state = n.state;
        s.asked = run.started + 2;
        s.answered = p.lastMs >= 0 ? s.asked + p.lastMs : 0;
        s.results = p.fresh;
        s.place = n.place;
        if (p.repeated > 0) s.extra.insert(ratsmap::kRepeated, p.repeated);
        run.steps << s;
        ++run.asked;
        run.answered += s.answered > 0 ? 1 : 0;
        run.results += s.results;
    }
    map.runs << run;
    map.figures.insert(ratsmap::kDhtNodes, 231);
    map.figures.insert(ratsmap::kMaxLinks, 30);
    map.figures.insert(ratsmap::kReachable, true);
    return map;
}

} // namespace

DemoNetwork demoRats()
{
    DemoNetwork d;
    qint64 torrents = 0;
    int i = 0;
    for (const Peer &p : kPeers) {
        if (p.torrents > 0) torrents += p.torrents;
        ServerEntry e;
        e.id = idOf(i++);
        e.name = QString::fromLatin1(p.program);
        if (e.name.isEmpty()) {
            e.name = MX_TR("rats peer %1").arg(outsideText(e.id.left(8)));
            e.ownName = true;
        }
        e.address = QString::fromLatin1(p.address);
        e.state = ConnState::Connected;
        e.files = p.files;
        d.servers << e;
    }
    // the words of the real plugin (RatsSearchPlugin::updateStatus)
    NetworkStatus st;
    st.state = ConnState::Connected;
    st.peers = i;
    st.filesOnline = torrents;
    st.listenPort = 4444;
    st.statusText = MX_TN("%1, ~%2 torrent indexed", "%1, ~%2 torrents indexed", torrents)
                        .arg(typedNoun(i, MX_TR("peer"))).num(QStringLiteral("%1M").arg(torrents / 1e6, 0, 'f', 1));
    d.status = st;
    d.map = ratsMap;
    return d;
}

} // namespace mx::mock

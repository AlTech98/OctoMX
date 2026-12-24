// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "Ed3k" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"

#include "mx/maps/ed3k_map.h"
#include "mx/ui_text.h"

namespace mx::mock {

namespace {
// an ID that looks like one and is the same at every start
QString idOf(int n)
{
    quint64 a = quint64(n) * 0x9e3779b97f4a7c15ull + 0x1234567ull, b = a;
    a = (a ^ (a >> 30)) * 0xbf58476d1ce4e5b9ull;
    b = (b ^ (b >> 27)) * 0x94d049bb133111ebull;
    return QStringLiteral("%1%2").arg(a ^ (a >> 31), 16, 16, QLatin1Char('0')).arg(b ^ (b >> 31), 16, 16, QLatin1Char('0'));
}
QString addressOf(int n)
{
    const char *nets[] = {"192.0.2.%1:%2", "198.51.100.%1:%2", "203.0.113.%1:%2"};
    return QString::fromLatin1(nets[n % 3]).arg(3 + (n * 37) % 250).arg(4662 + (n * 7) % 40);
}
constexpr int kIndex = 1, kRelay = 2, kUser = 10, kNode = 100;
constexpr int kBuckets[] = {10, 10, 9, 10, 8, 6, 4, 3, 1, 1};   // contacts by the bits they share with us
constexpr int kContacts = 62;

NetworkMap demoMap(qint64 now)
{
    using namespace ed3kmap;
    constexpr qint64 s = 1000, min = 60 * s;
    NetworkMap m;
    const auto open = [&](int n, Kind kind, int roles, const char *program, qint64 since, int ms) {
        MapNode x;
        x.id = idOf(n);
        x.kind = kind;
        x.name = QString::fromLatin1(program);
        x.address = addressOf(n);
        x.transport = QStringLiteral("udp");
        x.since = now - since - 25 * s;
        x.answerMs = ms;
        x.extra.insert(Open, true);
        x.extra.insert(Roles, roles);
        return x;
    };
    m.nodes << open(kRelay, Relay, RoleRelay | RoleRouter, "OctoMX 6.13", 112 * min, 44)
            << open(kRelay + 1, Relay, RoleRelay | RoleRouter, "eMuleQt 0.8.17", 34 * min, 58)
            << open(kIndex, IndexNode, RoleIndex, "ed3k index 0.4", 130 * min, 31);
    const struct { const char *file; int way; bool viaRelay; int minutes, ms; const char *program; } users[] = {
        {"Big Buck Bunny.mkv", 0, false, 40, 131, "OctoMX 6.13"},        {"Big Buck Bunny.mkv", 0, false, 37, 111, "eMuleQt 0.8.17"},
        {"Big Buck Bunny.mkv", 1, false, 13, 110, "OctoMX 6.13"},        {"Sintel.mkv", 0, false, 27, 58, "OctoMX 6.12"},
        {"Elephants Dream.mkv", 2, true, 29, 80, "OctoMX 6.13"},         {"Elephants Dream.mkv", 3, true, 7, 83, "eMuleQt 0.8.16"},
        {"Night on Bald Mountain.flac", 2, false, 4, 21, "OctoMX 6.13"},
    };
    int n = kUser;
    for (const auto &u : users) {
        MapNode x = open(n++, User, RoleUser, u.program, u.minutes * min, u.ms);
        const QString file = QString::fromLatin1(u.file);
        if (u.way < 2) x.extra.insert(u.way == 0 ? Downloads : WaitsFor, QStringList{file});
        else x.extra.insert(u.way == 2 ? Upload : UploadWaits, file);
        x.inbound = u.way >= 2;
        if (u.viaRelay) x.via = idOf(kRelay);
        m.nodes << x;
    }
    // the routing table: some of its contacts are connected now
    int k = 0;
    for (int bits = 0; bits < int(std::size(kBuckets)); ++bits)
        for (int i = 0; i < kBuckets[bits]; ++i, ++k) {
            MapNode x;
            if (k % 4 == 1) {
                x = open(kNode + k, Router, RoleRouter, k % 3 ? "OctoMX 6.13" : "eMuleQt 0.8.17", (k * 5 % 23) * s, 24 + k * 13 % 160);
            } else {
                x.id = idOf(kNode + k);
                x.kind = Router;
                x.address = addressOf(kNode + k);
                x.transport = QStringLiteral("udp");
                x.extra.insert(Roles, int(RoleRouter));
            }
            const int check = (k * 17 + 5) % 13;
            x.state = check == 0 && k % 4 != 1 ? CheckFailed : check < 3 && k % 4 != 1 ? CheckDue : Checked;
            x.heard = now - (x.state == Checked ? 2 + k % 50 : 65 + k % 40) * min;
            const quint64 place = (0x8000000000000000ull | (quint64(k) * 0x1f3d5b79a7c5e311ull >> 1)) >> bits;
            for (int b = 7; b >= 0; --b) x.place += char(place >> (8 * b));
            m.nodes << x;
        }
    QVariantMap &f = m.figures;
    f = {{ReachNow, int(ReachClosed)}, {Reachable, true}, {OwnId, idOf(0)}, {OwnAddress, QStringLiteral("203.0.113.7:4662")}, {CanStore, true},
         {FilesRead, 171}, {FilesWaiting, 16}, {PlacesDone, 158}, {PlacesWaiting, 13}, {PlacesFailed, 0},
         {WordsDone, 402}, {WordsWaiting, 61}, {WordsFailed, 5}, {WordsFull, 24}, {Serves, false}};
    return m;
}
} // namespace

DemoNetwork demoEd3k()
{
    DemoNetwork d;
    NetworkStatus st;
    st.state = ConnState::Connected;
    st.statusText = MX_TT("Connected (%1, %2)").arg(typedNoun(kContacts, MX_TR("node"))).arg(typedNoun(1, MX_TR("index node")));
    st.peers = kContacts + 1;
    st.primaryLinks = 1;
    st.firewalled = true;
    st.listenPort = 4662;
    d.status = st;
    // the nodes the user added: the index node is connected, the other one is not
    for (const int n : {kIndex, 90}) {
        ServerEntry e;
        e.id = idOf(n);
        e.address = addressOf(n);
        e.state = n == kIndex ? ConnState::Connected : ConnState::Disconnected;
        e.name = n == kIndex ? QStringLiteral("ed3k index 0.4") : e.id.left(12);
        e.isStatic = true;
        d.servers << e;
    }
    d.map = &demoMap;
    return d;
}

} // namespace mx::mock

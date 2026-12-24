// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "eD2k" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"

#include "mx/maps/ed2k_map.h"

namespace mx::mock {

using namespace mx::ed2kmap;

namespace {

struct Server {
    const char *name, *address;
    int state, answerMs, minutes;        // measured this many minutes ago
    qint64 users, files;
    int fails, can;
    // the last search: rows it sent, those that were new; -1: silent, -2: not asked
    int sent, fresh;
};
// the first three are the rows of mock_data.cpp
const Server kServers[] = {
    {"eMule Security No1", "45.82.80.155:5687", LoggedIn, 48, 9, 512341, 98123456, 0, Obfuscation | LargeFiles | Compression, 201, 200},
    {"DonkeyServer No2", "198.51.100.10:4661", Connecting, 124, 14, 21400, 3900000, 1, LargeFiles, 40, 12},
    {"GrupoTS Server", "203.0.113.5:4232", Answers, 71, 2, 241800, 52900000, 0, Obfuscation | LargeFiles, 97, 44},
    {"Nordlicht", "203.0.113.24:4661", Answers, 36, 6, 96120, 18400000, 0, Obfuscation | LargeFiles, 80, 31},
    {"Mistral", "192.0.2.198:4661", Answers, 92, 1, 58300, 9100000, 0, LargeFiles, 51, 17},
    {"Tramontana", "203.0.113.179:4661", Answers, 63, 3, 12900, 2700000, 0, Obfuscation | LargeFiles, 22, 8},
    {"Sierra Norte", "192.0.2.135:4661", Answers, 210, 11, 8200, 1200000, 0, LargeFiles, 14, 3},
    {"Night Owl", "198.51.100.189:4661", Answers, 335, 13, 1450, 210000, 0, 0, 6, 0},
    {"Kiosk 24", "198.51.100.80:4661", Answers, 158, 8, 640, 88000, 0, LargeFiles, -1, 0},
    {"Campus Relay", "198.51.100.221:4661", NoAnswer, -1, 0, 4100, 600000, 3, 0, -3, 0},
    {"Lighthouse", "203.0.113.191:4661", NoAnswer, -1, 0, 29800, 700000, 5, 0, -3, 0},
    {"", "192.0.2.61:4242", NotAsked, -1, 0, 0, 0, 0, 0, -3, 0},
};

NetworkMap mapAt(qint64 now)
{
    NetworkMap m;
    MapRun run;
    run.id = QStringLiteral("1");
    run.subject = QStringLiteral("open movie");
    run.started = now - 150000;
    run.ended = now - 118000;
    qint64 turn = run.started;
    for (const Server &s : kServers) {
        MapNode n;
        n.id = n.address = QString::fromLatin1(s.address);
        n.name = QString::fromLatin1(s.name);
        n.state = s.state;
        n.transport = s.state == LoggedIn ? QStringLiteral("tcp") : QStringLiteral("udp");
        n.answerMs = s.answerMs;
        if (s.answerMs >= 0) n.heard = now - qint64(s.minutes) * 60000 - 20000;
        if (s.files) n.size = s.files;
        if (s.users) n.extra.insert(kUsers, s.users);
        if (s.fails) n.extra.insert(kFails, qint64(s.fails));
        if (s.can) n.extra.insert(kCan, qint64(s.can));
        if (s.state == LoggedIn) {
            n.since = now - (3 * 3600 + 12 * 60 + 5) * qint64(1000);
            n.extra.insert(kLowId, true);
            n.extra.insert(kLowIdUsers, qint64(201877));
            n.extra.insert(kSoftFiles, qint64(5000));
            n.extra.insert(kHardFiles, qint64(20000));
            n.extra.insert(kVersion, QStringLiteral("17.15"));
        }
        m.nodes << n;

        if (s.sent == -3) continue;   // it gave no answer to the status request: not asked in a search
        MapStep st;
        st.node = n.id;
        st.heardOf = run.started;
        if (s.state == LoggedIn) {
            st.extra.insert(kTcp, true);
            st.extra.insert(kMore, true);
        }
        turn += 1000;
        st.asked = turn;
        ++run.asked;
        if (s.sent >= 0) {
            st.answered = turn + s.answerMs;
            st.extra.insert(kSent, s.sent);
            st.results = s.fresh;
            st.state = StepAnswered;
            ++run.answered;
            run.results += s.fresh;
        } else {
            st.state = StepAsked;
        }
        run.steps << st;
    }
    m.runs << run;
    m.figures = {{kOffered, 142}, {kWaiting, 37}, {kOverLimit, 0}, {kTooLarge, 8}, {kLimit, 5000}, {kPerPacket, 200},
                 {kPacketEveryMs, qint64(60000)}, {kNextPacket, now + 38000}, {kCallbacks, 27}};
    return m;
}

} // namespace

DemoNetwork demoEd2k()
{
    DemoNetwork d;
    for (const Server &s : kServers) {
        if (&s - kServers < 3) continue;
        ServerEntry e;
        e.net = Net::ED2K;
        e.id = e.address = QString::fromLatin1(s.address);
        e.name = *s.name ? QString::fromLatin1(s.name) : e.address;   // as the plugin names a server without a name
        e.state = ConnState::Disconnected;
        e.users = s.users ? s.users : -1;
        e.files = s.files ? s.files : -1;
        e.pingMs = s.answerMs;
        d.servers << e;
    }
    d.map = &mapAt;
    return d;
}

} // namespace mx::mock

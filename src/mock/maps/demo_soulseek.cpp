// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "Soulseek" of the Networks page. All data is invented: addresses of the ranges for
// documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"
#include "mx/maps/soulseek_map.h"
#include "mx/ui_text.h"

#include <QtCore/QSet>

#include <cmath>

namespace mx::mock {

using namespace mx::slskmap;

namespace {
const char kServer[] = "server.example.org:2242";
constexpr qint64 kMinute = 60000;

// the same numbers at every start
struct Dice {
    quint64 s;
    double next()                            // 0 to 1
    {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        return double(s >> 40) / double(1 << 24);
    }
    int below(int n) { return qMin(n - 1, int(next() * n)); }
};

QString inventedUser(Dice &d)
{
    static const char *a[] = {"radio", "paper", "old", "north", "quiet", "pixel", "tape", "blue", "river", "lamp", "cloud", "stone"};
    static const char *b[] = {"hut", "boat", "vinyl", "wind", "cat", "head", "bird", "field", "leaf", "moth"};
    return QString::fromLatin1(a[d.below(12)]) + QString::fromLatin1(b[d.below(10)]) + QString::number(10 + d.below(90));
}

MapNode link(int number, int state, const char *user, const char *address, qint64 since)
{
    MapNode n;
    n.id = QStringLiteral("link-%1").arg(number);
    n.kind = state == Searches ? Parent : Connection;
    n.state = state;
    n.name = QString::fromLatin1(user);
    n.address = QString::fromLatin1(address);
    n.transport = QStringLiteral("tcp");
    n.since = since;
    return n;
}

MapRun demoRun(qint64 now)
{
    Dice d{20261224};
    MapRun r;
    r.id = QStringLiteral("search-3");
    r.subject = QStringLiteral("field recordings");
    r.started = now - 2 * kMinute;
    r.ended = r.started + 25000;
    const char *open[] = {"oldvinyl15", "paperboat55", "kiwi17", "pixelcat60"};   // still connected (demoMap)
    // nobody twice, and none of those who are connected for something else
    QSet<QString> taken;
    for (const char *u : {"oldvinyl15", "paperboat55", "kiwi17", "pixelcat60", "radiohut60", "paperboat33", "northwind14", "lampmoth71", "riverbird77", "bluefield22", "stoneleaf48"})
        taken.insert(QString::fromLatin1(u));
    for (int i = 0; i < 109; ++i) {
        MapStep s;
        if (i < 4) s.node = QString::fromLatin1(open[i]);
        while (s.node.isEmpty() || (i >= 4 && taken.contains(s.node))) s.node = inventedUser(d);
        taken.insert(s.node);
        const double wait = d.next(), files = d.next(), queue = d.next();
        s.asked = r.started;
        s.answered = r.started + 400 + qint64(2600 * -std::log(1 - 0.998 * wait) + (i % 17 == 0 ? 6000 * d.next() : 0));
        s.results = 1 + int(60 * files * files * files * files);
        s.state = queue < 0.42 ? FreeSlot : queue < 0.8 ? ShortQueue : LongQueue;
        const double speed = 40.0 * 1024 * std::pow(600.0, d.next());
        s.extra.insert(answer::Speed, i % 9 == 4 ? qint64(0) : qint64(speed));
        s.extra.insert(answer::Waiting, s.state == FreeSlot ? 0 : s.state == ShortQueue ? 1 + d.below(19) : 20 + d.below(300));
        r.results += s.results;
        r.steps << s;
    }
    r.answered = int(r.steps.size()) + 9;
    return r;
}

NetworkMap demoMap(qint64 now)
{
    NetworkMap m;
    MapNode server;
    server.id = server.address = QString::fromLatin1(kServer);
    server.kind = Server;
    server.state = LoggedIn;
    server.transport = QStringLiteral("tcp");
    server.since = now - 3 * 60 * kMinute;
    m.nodes << server;

    MapNode parent = link(12, Searches, "tapehead", "198.51.100.2:51997", now - 22 * kMinute);
    parent.extra.insert(extra::Level, 5);
    m.nodes << parent;
    MapNode top;
    top.id = QStringLiteral("top-of-branch");
    top.kind = BranchTop;
    top.name = QStringLiteral("quietriver");
    m.nodes << top;

    MapNode in = link(31, FileIn, "radiohut60", "198.51.100.176:58638", now - 15 * kMinute);
    in.extra.insert(extra::File, QStringLiteral("Rain on a tin roof.flac"));
    in.inbound = true;
    MapNode out = link(24, FileOut, "paperboat33", "203.0.113.24:16600", now - 35 * kMinute);
    out.extra.insert(extra::File, QStringLiteral("Harbour at dawn.flac"));
    m.nodes << in << out;

    const struct { int state; const char *user, *address; bool inbound, server, hidden, claimed; int seconds; } rest[] = {
        {AboutFiles, "radiohut60", "198.51.100.176:41522", false, false, true, false, 912},
        {AnsweredYou, "oldvinyl15", "198.51.100.204:14297", true, false, false, true, 118},
        {AnsweredYou, "paperboat55", "192.0.2.204:33232", true, false, true, true, 117},
        {AnsweredYou, "kiwi17", "198.51.100.191:48337", false, true, false, false, 116},
        {AnsweredYou, "pixelcat60", "192.0.2.224:30645", true, false, false, true, 112},
        {YourAnswer, "northwind14", "198.51.100.177:33366", false, false, true, false, 4},
        {YourAnswer, "lampmoth71", "203.0.113.85:2234", true, true, false, false, 2},
        {Messages, "riverbird77", "192.0.2.101:36170", true, true, false, false, 41},
        {Messages, "bluefield22", "203.0.113.140:2240", true, false, true, false, 19},
        {Opening, "stoneleaf48", "", false, false, true, false, 0},
    };
    int number = 40;
    for (const auto &c : rest) {
        MapNode n = link(number++, c.state, c.user, c.address, c.seconds ? now - c.seconds * 1000 : 0);
        n.inbound = c.inbound;
        if (c.server) n.extra.insert(extra::ThroughServer, true);
        if (c.hidden) n.extra.insert(extra::Obfuscated, true);
        if (c.claimed) n.extra.insert(extra::Claimed, true);
        m.nodes << n;
    }
    m.runs << demoRun(now);
    m.figures = {{QString(figure::UserName), QStringLiteral("northwind_demo")}, {QString(figure::SearchSource), int(FromParent)},
                 {QString(figure::Level), 6}, {QString(figure::Folders), 14}, {QString(figure::Files), 187}, {QString(figure::Reached), true},
                 {QString(figure::NothingFits), QVariantMap{{m.runs.first().id, 9}}}};
    return m;
}

MapHistory demoHistory(qint64 now)
{
    Dice d{42};
    MapHistory h;
    h.from = now - 360 * qint64(h.stepMs);
    QList<qint64> passed, matched;
    double level = 40;
    for (int i = 0; i < 360; ++i) {          // a parent passes some 40 searches a second on
        level += (42 - level) * 0.06 + (d.next() - 0.5) * 9;
        passed << qint64(qMax(4.0, level) * h.stepMs / 1000);
        matched << qint64((1.6 + 1.2 * std::sin(i / 25.0) + 1.5 * d.next()) * h.stepMs / 1000);
    }
    h.values.insert(QString(counter::Passed), passed);
    h.values.insert(QString(counter::Matched), matched);
    return h;
}
}

DemoNetwork demoSoulseek()
{
    DemoNetwork d;
    NetworkStatus st;
    st.state = ConnState::Connected;
    st.statusText = MX_TT("Logged in");      // as SoulseekPlugin::status()
    st.peers = 1;
    d.status = st;
    ServerEntry e;                           // as SoulseekPlugin::servers()
    e.net = Net::Soulseek;
    e.id = e.address = QString::fromLatin1(kServer);
    e.name = MX_TR("Soulseek server");
    e.state = ConnState::Connected;
    e.description = MX_TT("Logged in");
    e.ownName = e.ownDescription = true;
    e.isStatic = true;
    d.servers << e;
    d.map = demoMap;
    d.history = demoHistory;
    return d;
}

} // namespace mx::mock

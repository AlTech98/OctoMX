// SPDX-License-Identifier: GPL-3.0-or-later
// [maps-1] Demo core: the tab "Web" of the Networks page. All data is invented: addresses of the names for
// documentation (*.example), names of free works, times counted from `now`.
#include "mock/maps/demo_maps.h"

#include "mx/maps/web_map.h"

namespace mx::mock {

namespace {
using namespace mx::webmap;

struct DemoIndex {
    const char *id, *name, *address;
    int state;                   // webmap::State
    int answerMs, lastCount;     // -1 = none
    int heardMin;                // minutes since its last good answer
    // the last search: ms after its start (asked < 0: not asked), its results, and those no other index had
    int asked, first, ended, results, only;
    bool more;
    int noReason;                // webmap::NoReason
    int seed;                    // the pattern of its last day
};
constexpr DemoIndex kIndexes[] = {
    {"open-shelf", "Open Shelf", "https://openshelf.example/", Answers, 1480, 54, 4, 40, 420, 1900, 54, 48, false, None, 3},
    {"torrent-library", "Torrent Library", "https://library.example/", Answers, 460, 100, 4, 30, 310, 780, 100, 61, true, None, 5},
    {"free-swarm", "Free Swarm", "https://freeswarm.example/", Answers, 230, 63, 4, 20, 190, 260, 63, 22, false, None, 7},
    {"seed-finder", "Seed Finder", "https://seedfinder.example/", Answers, 700, 40, 4, 40, 640, 1340, 40, 9, true, None, 11},
    {"distro-tracker", "Distro Tracker", "https://distros.example/", Answers, 1090, 0, 4, 30, 1120, 1120, 0, 0, false, None, 13},
    {"old-harbour", "Old Harbour", "https://harbour.example/", Fails, -1, 12, 190, 30, 0, 2580, 0, 0, false, None, 2},
    {"anime-corner", "Anime Corner", "https://anime.example/", Answers, 350, 5, 11, -1, 0, 0, 0, 0, false, WrongKind, 17},
    {"second-hand", "Second Hand Index", "https://secondhand.example/", Off, -1, -1, 0, -1, 0, 0, 0, 0, false, SwitchedOff, 0},
    {"my-index", "My Index", "https://index.example/", Fails, -1, 8, 300, -1, 0, 0, 0, 0, false, WaitsAfterFailure, 1},
};
constexpr qint64 kMin = 60 * 1000;

NetworkMap webDemoMap(qint64 now)
{
    NetworkMap m;
    const qint64 started = now - 4 * kMin;
    MapRun run;
    run.id = QStringLiteral("1");
    run.subject = QStringLiteral("open movie");
    run.started = started;
    for (const DemoIndex &d : kIndexes) {
        const bool harbour = d.state == Fails && d.asked >= 0;
        const TypedText why = harbour ? MX_TT("HTTP %1, refused by the site's bot protection").num(403)
                                      : MX_TT("timed out, not reachable from this connection");
        MapNode n;
        n.id = QString::fromLatin1(d.id);
        n.state = d.state;
        n.name = QString::fromLatin1(d.name);
        n.address = QString::fromLatin1(d.address);
        n.answerMs = d.answerMs;
        n.heard = d.state == Off ? 0 : now - d.heardMin * kMin;
        // a day in fields: a failure now and then, OctoMX was closed for some hours of the night
        QByteArray good(kFields, '\0'), bad(kFields, '\0');
        for (int i = 0; i < kFields && d.seed > 0; ++i) {
            if (i >= 21 && i < 33) continue;
            const bool late = d.state == Fails && i >= kFields - (harbour ? 6 : 10);
            const bool fails = late || (d.seed <= 2 ? i % (d.seed + 3) == 1 : i % (d.seed * 4) == d.seed);
            if (!late) good[i] = char(1 + i % 2);
            if (fails) bad[i] = 1;
            if (fails && d.seed <= 2) good[i] = 0;
        }
        n.extra.insert(Answered, good);
        n.extra.insert(FailedCount, bad);
        n.extra.insert(LastCount, d.lastCount);
        const qint64 next = now + (harbour ? 2 : 12) * kMin;
        if (d.state == Fails) {
            n.extra.insert(Failures, harbour ? 3 : 7);
            n.extra.insert(Why, reason(why));
            n.extra.insert(FailureKind, int(harbour ? Protected : Unreachable));
            n.extra.insert(NextTry, next);
        }
        m.nodes << n;

        MapStep s;
        s.node = n.id;
        s.extra.insert(Name, n.name);
        if (d.asked < 0) {
            s.state = NotAsked;
            s.extra.insert(NotAskedFor, d.noReason);
            if (d.noReason == WaitsAfterFailure) s.extra.insert(NextTry, next);
        } else {
            ++run.asked;
            s.state = harbour ? Failed : d.results > 0 ? Found : Nothing;
            s.heardOf = started;
            s.asked = started + d.asked;
            s.answered = harbour ? 0 : started + d.first;
            s.results = d.results;
            s.extra.insert(Ended, started + d.ended);
            if (d.results > 0) s.extra.insert(OnlyHere, d.only);
            if (d.id == QLatin1String("open-shelf")) s.extra.insert(NoHash, 6);
            if (d.more) s.extra.insert(More, true);
            if (harbour) {
                s.extra.insert(Why, reason(why));
                s.extra.insert(FailureKind, int(Protected));
            } else {
                ++run.answered;
            }
            run.ended = qMax(run.ended, started + d.ended);
        }
        run.steps << s;
    }
    run.results = 193;
    m.runs << run;
    m.figures.insert(DayFrom, (fieldOf(now) - kFields + 1) * kFieldMs);
    m.figures.insert(CountsSince, now - 26 * 60 * kMin);
    return m;
}
} // namespace

DemoNetwork demoWeb()
{
    DemoNetwork d;
    for (const DemoIndex &i : kIndexes) {
        ServerEntry e;
        e.id = QString::fromLatin1(i.id);
        e.name = QString::fromLatin1(i.name);
        e.address = QString::fromLatin1(i.address);
        e.state = i.state == Off ? ConnState::Disconnected : i.state == Fails ? ConnState::Error : ConnState::Connected;
        e.pingMs = i.answerMs;
        e.isStatic = e.id == QLatin1String("my-index");   // a definition the user installed
        d.servers << e;
    }
    d.map = webDemoMap;
    return d;
}

} // namespace mx::mock

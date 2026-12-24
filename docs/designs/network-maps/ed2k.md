# Network map: eD2k servers

Status: built. The texts are English until the translations come in one pass. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![eD2k servers](mockups/ed2k.png)

All data in the picture is invented.

## What it answers

- Am I on a good server, or is another one faster and larger?
- Are my files offered there, and why not all of them?
- Did the search reach other servers, and did they add anything?

## The panes

1. **Servers** by answer time (across) and users (up), the size is the number of files. The one logged in to has a second
   ring: green with a High ID, yellow with a Low ID. Servers that did not answer stand in a column of their own at the right,
   and beside it those that were not measured in this session.
2. **Your files on this server:** offered, waiting for their packet, over the server's limit or too large for it (one
   colour, the words tell them apart). Under the squares: how long it takes until all are offered. The tool tip has the time of
   the next packet.
3. **Found for the last search,** one bar per server: the one logged in to (TCP) and those asked over UDP. A bar is what the
   server brought that no other had sent before, so the bars add up to the search. The tool tip also has what it sent in all.
4. **Servers,** the list. The menu is the one of the server list (Connect, Disconnect, Remove).

## In the tab

Pane 4 is the list of the tab and has every row and entry of today's list. Above it are `Add`, `Edit`, `Remove`, `Find .MET`,
`Import .MET` and `Export .MET`. `View Server Messages` is in the menu, and in the header for the whole network. A double click
**in the list** connects, as today. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code |
|---|---|
| Name, address, users, files, answer time, failures, limits, what it can do | `ServerInfo` in [ed2k_servermet.h](../../../src/net/ed2k/ed2k_servermet.h) |
| The server logged in to, High ID or Low ID | `ServerManager::current()`; since when: `m_loginAtMs`, new |
| Offered, waiting, over the limit, too large | `m_offered` and the counts `refreshOfferPlan()` now keeps of its plan |
| When the next packet is due | `m_lastOfferAtMs`, new: a point in time, `OfferState::dueMs` is worked out again at each call and moves by a millisecond |
| Results per server | `SearchRecorder` in [ed2k_map.h](../../../src/net/ed2k/ed2k_map.h), new |

## The code

[ed2k_map.h](../../../src/api/mx/maps/ed2k_map.h) of the API has the states and key names, [ed2k_map.cpp](../../../src/net/ed2k/ed2k_map.cpp)
the recorder and `ServerManager::fillMap()`, [view_ed2k.cpp](../../../src/ui/pages/maps/view_ed2k.cpp) the panes.

`emitHits()` is called from two places that both know the server: the TCP answer and `handleUdp()`. Both pass the server's id,
and `emitHits()` tells the recorder how many rows came and how many were new to the search. `pumpSearch()` and
`pumpUdpSearch()` say when a server was asked. The last five searches of the user are kept, the view shows the newest. Searches the
program makes by itself (`SearchQuery::background`) are not kept, because no pane shows them. They count in the counter `results`.

States of a step: not asked, asked, answered, nothing found. A server that is asked over UDP and has nothing may not answer at all,
so an ended search says `nothing or no answer` there. Not asked: the search was full or ended before the server's turn.

States of a server: not asked yet, logged in, connecting, answers, no answer. `extra` has users, Low ID users, limits, version, failed
logins and what it can do. Whether it compresses is only known of the server logged in to.

Counters: files offered (a level), callback requests, results. No pane draws them over time. The callback requests of the session are in
the tool tip of pane 2.

## Limits and honesty

- **A server that answers is asked for its state once in a session and then every 4 hours** (`pumpUdpPings()`). The answer
  time can be old. The list says when it was measured, and the mockup is too optimistic here with its few minutes.
- **A server that stays silent is asked again and again,** about every 16 seconds when it is the only one: `lastPingTime` is only
  set by an answer, so the 4 hours never begin. That is how the engine was before the map, and the map does not change it.
- `No answer` means at least two questions of 15 seconds each without one. Until then the server is `not asked yet`.
- An answer time of 0 means not measured. Such a server stands at the right edge under `not measured`, not at 0 ms. A time
  in `server.met` is no measurement of this session either, and in a downloaded list it is somebody else's: it is not shown.
- An answer to a search over UDP does not say to which search it belongs. The engine gives it to the newest one, and so does the
  map: a server can stand in a search that did not ask it.
- Users and files are the server's own words. Fake servers claim millions, so the size of a dot is limited and the scale is
  logarithmic.
- With thousands of shared files a square of pane 2 stands for several files, and the pane says for how many. The plugin
  sends the counts, not the files. Files that have no eD2k hash yet are in none of the counts.
- With a Low ID the ring of the current server is yellow, and the header says `others cannot reach you directly`.

## Tests

`tests/ed2k/tst_ed2k_map.cpp`: a TCP server and two UDP servers with overlapping results, the counts add up to the total of the
search; a server that is silent; a search that is full before the second server; Low ID and High ID with the counts of the files; an
absurd number of users; reading the map sends nothing. `tests/ui/tst_map_ed2k.cpp`: the view with the demo core.

## Decided

`Connect` asks no question. On a dot it is only in the menu; a double click there goes to its row in the list and connects nothing. A double click in the list connects.

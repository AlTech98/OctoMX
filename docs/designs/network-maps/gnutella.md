# Network map: Gnutella

Status: built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![Gnutella](mockups/gnutella.png)

All data in the picture is invented. It was drawn before the map was built; where it differs, the text below is right.

## What it answers

- Am I linked to good ultrapeers, or do the links come and go?
- How far does my search travel, and who answers it?
- Do the ultrapeers know my files (the search table)?

## The panes

1. **Who answered** the last search, in rings by distance: your ultrapeers inside, then users 1, 2, 3 and more hops behind
   them. Direct is a full dot, firewalled a ring, busy a square; the size says how many files match. An ultrapeer that has
   matching files itself (0 hops) says so in its tool tip. One that brought answers and has closed since stays in the picture,
   gray and without a line to you.
2. **Messages in the last minute** by kind, received and sent. The tool tip has the last hour as well. The last minute and not an
   average: a search table is sent so rarely that an average would always say 0.
3. **The search table** for the ultrapeers: how full it is and how many of the links have it as it is now. A square of the
   picture is 64 of the 65,536 slots. Which link has it is a column of the list.
4. **Ultrapeers,** the list: address, program, state, ping, bytes, link (`TLS, deflate`), search table, users found.

## In the tab

Pane 4 is the list of the tab. It also has the remembered ultrapeers without a link that today's list shows, with `Connect`
in their menu. Above it are `Add`, `Edit` and `Remove`. The number of known ultrapeers is in the header. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | Was there before |
|---|---|---|
| Ultrapeers: address, program, state, answer time, bytes, messages, encryption, since when | `UltrapeerConnection` in [gnut_connection.h](../../../src/net/gnutella/gnut_connection.h) | Yes |
| The search table and when each link got it | `m_qrp`, `qrpLinks()`, `QrpTable::filled()` in [gnut_qrp.h](../../../src/net/gnutella/gnut_qrp.h) | Yes |
| Known ultrapeers not linked to | `HostCache` in [gnut_hostcache.h](../../../src/net/gnutella/gnut_hostcache.h) | Yes |
| Who answered | `onQueryHit()` reads `QueryHit` and passes the files on | The answer itself was not kept |
| Distance of an answer | `Message::hops` | Read, was not kept |
| Messages by type | Only totals (`messagesIn()`, `messagesOut()`) | **New** |

## New code

[gnut_map.h](../../../src/net/gnutella/gnut_map.h) and `gnut_map.cpp`; the names of all keys are in
[gnutella_map.h](../../../src/api/mx/maps/gnutella_map.h).

- `MapSearches` keeps the last five searches of the user, apart from `SearchState`, which is dropped 15 minutes after a search.
  `onQueryHit()` adds one step per user (`serventGuid`), after the check for own answers: hops, `from` = the ultrapeer that
  brought it, files, firewalled, busy, program, time. A user who answers through two ultrapeers is one step with the shorter
  way, and a file that came twice counts once. Answers that come after the end of a search are not recorded, as they are
  not in the list of results. Searches the program makes by itself (`SearchQuery::background`) are not recorded.
- `MessageCounts`: counters by kind, one set for all links, counted in `UltrapeerConnection` where the totals are. **Six kinds and not
  nine:** a network has at most 12 counters. Query, query hit, push, ping and pong, search table, all others.

Snapshot: node `kind` ultrapeer; `state` connecting, greeting (the handshake runs), linked; `answerMs`, `since`, `transport`
(`tcp` or `tls`); `extra`: bytes, messages, whether the link has the current search table, compression, whether it takes
searches now, push proxy, users found. **There is no state `closing`:** a link that closes leaves the plugin's list at once.
Figures: slots filled of 65,536 and how they are spread, files shared, known ultrapeers, own reachability, links wanted.

## Limits and honesty

- **The way of an answer is not known,** only its length and the last ultrapeer. So the line from that ultrapeer to the user
  is dotted and has no stations in between.
- Hops are written by others and can be wrong. Over 7 counts as 7, and that ring says `7 or more`.
- A user is counted also when none of the files in the answer match the search. The tool tip then says 0 matching files.
- **The address in an answer is what that program says.** A user behind a router often has a private one. The map then shows
  `firewalled` and no address, as the source finder treats it. When the ultrapeer itself is on a private network, private
  addresses are kept, also as there.
- A search goes to every linked ultrapeer at once. How far each of them passes it on is its own decision, and it stops when
  it hears that there are enough results. So a quiet ring can mean "not asked", and the map cannot tell the difference.
- The searches of others are counted. Their words are not in the map.

## Tests

- `tests/gnutella/tst_gnutella_map.cpp`, one leaf on two ultrapeers: answers with set hops; the same user through both; an answer
  without an address; own answers do not count; counts by kind for a recorded exchange; a changed share makes the search table
  of a link old until the new one is sent; reading the map sends nothing; words of others are nowhere in it; the limits.
- `tests/ui/tst_map_gnutella.cpp`: the view with the demo core at 100, 125, 150 and 200 %.

## Decided

Known but unlinked ultrapeers are not in the picture, there can be 2,000. Their number is in the header, and the ones that
worked before are in the list.

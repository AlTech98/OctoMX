# Network map: Gnutella

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![Gnutella](mockups/gnutella.png)

All data in the picture is invented.

## What it answers

- Am I linked to good ultrapeers, or do the links come and go?
- How far does my search travel, and who answers it?
- Do the ultrapeers know my files (the search table)?

## The panes

1. **Who answered** the last search, in rings by distance: your ultrapeers inside, then users 1, 2, 3 and more hops behind
   them. Colours: direct, firewalled, busy.
2. **Messages per minute** by type, received and sent.
3. **The search table** sent to the ultrapeers: how full it is, and which link has the current one.
4. **Ultrapeers,** the list.

## In the tab

Pane 4 is the list of the tab. It also has the remembered ultrapeers without a link that today's list shows, with `Connect`
in their menu. Above it are `Add`, `Edit` and `Remove`. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| Ultrapeers: address, program, state, answer time, bytes, messages, encryption, since when | `UltrapeerConnection` in [gnut_connection.h](../../../src/net/gnutella/gnut_connection.h) | Yes |
| The search table and when each link got it | `m_qrp`, `qrpLinks()`, `QrpTable::filled()` in [gnut_qrp.h](../../../src/net/gnutella/gnut_qrp.h) | Yes |
| Known ultrapeers not linked to | `HostCache` in [gnut_hostcache.h](../../../src/net/gnutella/gnut_hostcache.h) | Yes |
| Who answered | `onQueryHit()` reads `QueryHit` and passes the files on | The answer itself is not kept |
| Distance of an answer | `Message::hops` | Read, not kept |
| Messages by type | Only totals (`messagesIn()`, `messagesOut()`) | **New** |

## New code

- `SearchState` gets a `MapRun`. `onQueryHit()` in [gnut_search.cpp](../../../src/net/gnutella/gnut_search.cpp) adds one step
  per user (`serventGuid`), after the check for own answers: hops, `from` = the ultrapeer that brought it, files, firewalled,
  busy, program, time. A user who answers through two ultrapeers is one step with the shorter way.
- Counters by type in `UltrapeerConnection`, where the totals are counted. Eight types and one for all others, in each
  direction.

Snapshot: node `kind` ultrapeer; `state` connecting, linked, closing; `answerMs`, `since`, `transport` (`tcp` or `tls`);
`extra`: bytes, messages, whether the link has the current search table. Figures: slots filled of 65,536, known ultrapeers,
own reachability, links wanted.

## Limits and honesty

- **The way of an answer is not known,** only its length and the last ultrapeer. So the line from that ultrapeer to the user
  is dotted and has no stations in between.
- Hops are written by others and can be wrong. Over 7 counts as 7.
- **The address in an answer is what that program says.** A user behind a router often has a private one. The map then shows
  `firewalled` and no address, as the source finder treats it.
- A search goes to every linked ultrapeer at once. How far each of them passes it on is its own decision, and it stops when
  it hears that there are enough results. So a quiet ring can mean "not asked", and the map cannot tell the difference.
- The searches of others are counted. Their words are not in the map.

## Tests

`tests/gnutella/tst_gnutella_loopback.cpp`: answers with set hops through two ultrapeers; the same user twice; a private
address; own answers do not count; counts by type for a recorded exchange; a changed share makes the search table of a link
old until the new one is sent.

## Open questions

1. Should known but unlinked ultrapeers be in the picture? There can be 2,000. Proposal: a number in the summary only.

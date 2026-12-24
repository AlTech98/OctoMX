# Network map: eD2k servers

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![eD2k servers](mockups/ed2k.png)

All data in the picture is invented.

## What it answers

- Am I on a good server, or is another one faster and larger?
- Are my files offered there, and why not all of them?
- Did the search reach other servers, and did they add anything?

## The panes

1. **Servers** by answer time (across) and users (up), the size is the number of files. The one logged in to has a second
   ring. Servers that did not answer stand in a column of their own at the right.
2. **Your files on this server:** offered, waiting for their packet, over the server's limit or not possible.
3. **Found for the last search,** one bar per server: the one logged in to (TCP) and those asked over UDP.
4. **Servers,** the list. The menu is the one of the server list (Connect, Disconnect, Remove).

## In the tab

Pane 4 is the list of the tab and has every row and entry of today's list. Above it are `Add`, `Edit`, `Remove`, `Find .MET`,
`Import .MET` and `Export .MET`. `View Server Messages` is in the menu, and in the header for the whole network. A double click
**in the list** connects, as today. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| Name, address, users, files, answer time, failures, limits, what it can do | `ServerInfo` in [ed2k_servermet.h](../../../src/net/ed2k/ed2k_servermet.h), `ServerManager::list()` | Yes |
| The server logged in to, High ID or Low ID, since when | `ServerManager::current()` | Yes |
| Offered, offerable, the server's limit | `offeredCount()`, `offerableCount()`, `fileCap()` | Yes |
| When the next packet is due | `OfferState::dueMs` through `offerState()` | Yes |
| Total results of a search | `ServerSearch::results` in [ed2k_server.h](../../../src/net/ed2k/ed2k_server.h) | Only the total |
| Results per server | Nothing | **New** |

## New code

`ServerSearch` gets a `MapRun`. `ServerManager::emitHits()` is called from two places that both know the server: the TCP
answer and `handleUdp()`. Both pass the server's id, and `emitHits()` adds the number of rows that were new to the search.
`pumpUdpSearch()` notes when a server was asked.

States of a step: asked, answered, nothing found, not asked (the search was full or stopped before its turn). A server that
is asked over UDP and has nothing may not answer at all, so the text is `nothing found or no answer`.

Snapshot: node `kind` server, `state` = logged in, connecting, answers, no answer, never asked; `answerMs` =
`ServerInfo::ping`; `size` = files; `extra`: users, low ID users, `softFiles`, `hardFiles`, version, flags as numbers.
Counters: files offered (a level), callback requests, results.

## Limits and honesty

- **A server is asked for its state once in a session and then every 4 hours** (`pumpUdpPings()`), which is polite and stays
  so. The answer time can be old. The list says when it was measured, and the mockup is too optimistic here with its few
  minutes.
- An answer time of 0 means not measured. Such a server stands at the right edge under `not measured`, not at 0 ms.
- Users and files are the server's own words. Fake servers claim millions, so the size of a dot is limited and the scale is
  logarithmic.
- With thousands of shared files a square of pane 2 stands for several files. The plugin sends the counts, not the files.
- With a Low ID the ring of the current server is yellow, and the summary says `others cannot reach you directly`.

## Tests

`tests/ed2k`: a TCP server and two UDP servers with overlapping results, the counts add up to the total of the search; a
server that is silent; a search that is full before the second server; Low ID; an absurd number of users.

## Open questions

1. Should `Connect` in the picture need a question? A click by mistake costs the current login. Proposal: on a dot only in the
   menu, never on a double click.

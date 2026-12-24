# Network map: Soulseek

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![Soulseek](mockups/soulseek.png)

All data in the picture is invented.

## What it answers

- Who answered my search, and from whom would a download start soon?
- Do the searches of others reach me at all? Without them nobody finds my files.
- Which connections are open, and what for?

## The panes

1. **Who answered** the last search. Across: seconds until the answer. Up: the speed the user reports. The colour is the
   queue: free slot, short, 20 or more waiting. The size is the number of files that fit.
2. **Your place in the search tree:** the top of the branch, your parent, you, and the server beside it.
3. **Searches of others per second:** passed to you, and answered with files of yours.
4. **Connections to users,** the list.

## In the tab

The Soulseek server is the first row of pane 4. `Connect` and `Disconnect` on it log in and out, and `View Server Messages`
opens its messages. Without an account the header says so, and `Settings...` leads to the page for it. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| Parent, own level, top of the branch, candidates | `m_parent`, `m_level`, `m_root`, `m_candidates` in [slsk_plugin_impl.h](../../../src/net/soulseek/slsk_plugin_impl.h) | Yes |
| Speed, free slot, queue, files of an answer | `SearchResponse` in [slsk_proto.h](../../../src/net/soulseek/slsk_proto.h) | Read, turned into results, then gone |
| When an answer came | `Search::sentAt` is there, the answer's time is not kept | **New** |
| Searches passed to us | `m_parentSearches` counts within one second, as a guard | **New:** a total |
| Searches answered | `AnswerStats::matched` in [slsk_trace.h](../../../src/net/soulseek/slsk_trace.h) | Yes |
| Connections: user, kind, direction, age | `m_links`, `PeerLink` in [slsk_link.h](../../../src/net/soulseek/slsk_link.h) | Yes; whether it is obfuscated needs an accessor |
| Shared folders and files the server was told | `ShareCountsTrace` | Yes |

## New code

- `Search` gets a `MapRun`. `onSearchResponse()` adds one step per user after its checks: time, speed, slot, queue, number of
  files that passed the filters. A second answer of the same user adds to the first.
- One counter where searches of others come in. There are three ways: from the parent, wrapped by the server, and directly
  from the server. All three end in `answerSearch()`, so it counts there, in the first line: the function returns early when
  nothing is shared or the pace is reached.

Snapshot: node `kind` server, parent, top of the branch, connection. For a connection `state` is the purpose, worked out from
what `PeerLink` knows: type `F` is a file transfer, `brief` or `answered` belongs to a search, the parent is the parent, the
rest are messages. `extra`: `throughServer` (`pierced`), `obfuscated`. Figures: level, login state, shared folders and files,
port reachable or not.

## Limits and honesty

- **Of the tree only three things are known:** the own level, the parent, and the name of the top. The levels between are
  drawn as empty boxes with `not known to us`. OctoMX is a leaf and passes nothing on, so there is nothing below.
- When there is no parent the server sends the searches itself, or nothing comes. The picture shows which.
- The speed is what the other program reports, not a measurement. Many report 0; they stand on a line of their own at the
  bottom.
- An answer without any fitting file is not in the picture. The summary counts it: `118 users answered, 9 of them with
  nothing that fits`.
- A popular search is cut off by the limits of the results list. The picture then shows those who came first, and says so.
- The words others search for are not in the map. The counter has no text.

## Tests

`tests/soulseek` with `fake_server.h` and `soulseek_node.h`: answers at set times; two answers of one user; a parent that
changes its level; no parent; the counter for all three ways; a connection the server arranged.

## Open questions

1. A click on a user in pane 1: go to that user's rows on the Search page? It would be the most useful action, but the search
   may be closed already.

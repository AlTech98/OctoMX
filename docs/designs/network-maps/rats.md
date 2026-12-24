# Network map: Rats

Status: built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![Rats](mockups/rats.png)

All data in the picture is invented. It is older than the tab: the colours, the words of the legend and the columns are the ones
described below.

## What it answers

- Which peers are linked, and how many torrents do they know?
- Who answers searches, how fast, and with anything new?
- Can others reach me?

## The panes

1. **Peers by time to the first result.** You are in the middle, slower peers are further out, those who gave nothing or have no
   time yet are on the edge. Twice the time is always the same step outwards, from 125 ms to 8 s. This scale is fixed, so no
   peer moves because another one is slower. The size is the number of torrents a peer says it has. The line says who opened
   the link: `they called`, relayed (dotted), and without colour the links you opened.
2. **Results per peer** for the newest search: new ones and those another peer had given already.
3. **Peers,** the list: `Peer`, `Program`, `Address`, `Opened`, `Link`, `Torrents`, `Files`, `First Result`, `Last Search`,
   `Connected`.

What a peer did for the newest search has a word in the list and a colour with a shape in the picture:

| Word | Meaning | Looks like |
|---|---|---|
| `gave results` | At least one torrent nobody had brought before | Green, full |
| `nothing new` | Only torrents another peer had brought already | Blue square |
| `nothing yet` | Asked, the search still runs | Yellow ring |
| `gave nothing` | The search is over and nothing came | Gray ring |
| `not asked` | Linked after the search, or there was none | Gray square |

`nothing yet` and `gave nothing` never meet in one search, so the legend has only the one that fits.

## In the tab

Pane 3 is the list of the tab. `Disconnect` works on a peer, `Copy ID` is in its menu, and there is nothing to add or remove. See
[tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| Address, direction, TCP, UDP or relayed, program | `RatsPeer` in [rats_node.h](../../../src/net/overlay/rats_node.h) | Yes |
| Version, torrents, files, since when, searches sent | `PeerMeta` in [rats_search_plugin.h](../../../src/net/overlay/rats_search_plugin.h) | Yes |
| Who answered a search, when, new and repeated results | `MapSearch` in the same file | New |
| Nodes of the DHT behind it | `RatsNode::dhtNodes()` | A number only |

## In the code

[rats_map.cpp](../../../src/net/overlay/rats_map.cpp) has all of it, with one line in each of `search()`, `sendQuery()`,
`onHit()`, `finish()` and `cancelSearch()`. `m_mapSearches` keeps the user's last five searches as a `MapRun` each, apart from
`ActiveSearch`, because a search is forgotten there when it ends.

- `mapAsked()` adds a step for the peer with the time it was asked. A peer asked again over a new link starts again; after a
  changed route its time goes on, because the first request may have arrived.
- `mapAnswer()` notes the first result and counts. New means that this peer was the first to bring this torrent to this search
  (`seen`); one that another peer had brought counts as repeated.
- **Every peer is asked twice,** for names (`searchTorrent`) and for files (`searchFiles`), and often answers both with the same
  torrent. It counts once per peer and search. Otherwise a peer would seem to repeat what others gave.
- A result that comes when the search has its maximum is neither new nor repeated. It is counted apart
  (`3 new, 5 repeated, 2 above the maximum`).
- The time also goes into `PeerMeta` as the average of the last five searches the peer answered, so it has a place before the
  next search.

**An answer does not say which search it belongs to.** The plugin finds out by comparing words. The map counts an answer only
where that comparison matched. With two searches at once that have words in common an answer can count for both, as it does
in the results. A late answer to the first search can then give the second one a time that is too short.

Snapshot ([rats_map.h](../../../src/api/mx/maps/rats_map.h)): node `kind` peer; `state` as in the table above; `name` = program and
version; `size` = torrents; `extra`: files, `gotInfo`, and the numbers of the newest search. Figures: DHT nodes, the limit of
links (30), and whether others can reach you. The last one is `true` when a peer opened its link to you, `false` when nobody
did for two minutes, and missing before that. There are no counters and no chart over time.

## Limits and honesty

- **A peer without results sends nothing.** Slow, empty and broken look the same, so the text is `nothing yet` and later
  `gave nothing`, never `failed`.
- The time contains the peer's own search in its index, not only the way there. The axis says `time to the first result`.
- The adult filter drops answers before they are counted. The map then shows fewer than the peer sent.
- Of the DHT there is only a number, and which peers are linked to each other is not known.
- OctoMX has no index of its own to offer. The view says so in the line of the state (`you offer no index`) and in the tool tip
  of `You`, because people wonder why nobody asks them.
- The limit of links is for peers that call. OctoMX itself can have a few more.
- A relayed peer often has no address. If it has one, it is the one the peer tells about itself.

## Tests

- [tst_rats_map.cpp](../../../tests/overlay/tst_rats_map.cpp), the real plugin and small fake peers over 127.0.0.1: overlapping
  torrents; a peer that never answers; one that comes during the search; two searches with a word in common; the maximum of a
  search; a claim of a billion torrents; reading the map sends nothing.
- [tst_map_rats.cpp](../../../tests/ui/tst_map_rats.cpp), the view with the demo core.

## Open questions

1. Rats and OctoMX look alike in pane 1. Is it better to use the same rings for both? Proposal: yes, the same painter with
   another meaning of distance. Both maps were built at the same time in files of their own, so each has its painter for now.

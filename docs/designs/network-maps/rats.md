# Network map: Rats

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![Rats](mockups/rats.png)

All data in the picture is invented.

## What it answers

- Which peers are linked, and how many torrents do they know?
- Who answers searches, how fast, and with anything new?
- Can others reach me?

## The panes

1. **Peers by time to the first answer.** You are in the middle, slower peers are further out, those who gave nothing are on
   the edge. The size is the number of torrents a peer says it has. The line says who opened the link.
2. **Answers per peer:** new ones and those another peer had given already.
3. **Peers,** the list.

## In the tab

Pane 3 is the list of the tab. `Disconnect` works on a peer, and there is nothing to add or remove. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| Address, direction, TCP, UDP or relayed, program | `RatsPeer` in [rats_node.h](../../../src/net/overlay/rats_node.h) | Yes |
| Version, torrents, files, since when, searches sent | `PeerMeta` in [rats_search_plugin.h](../../../src/net/overlay/rats_search_plugin.h) | Yes |
| Who answered the running search | `ActiveSearch::answeredBy` | Only names |
| Time of the first answer, new and repeated ones | Nothing | **New** |
| Nodes of the DHT behind it | `RatsNode::dhtNodes()` | A number only |

## New code

`ActiveSearch` gets a `MapRun`:

- `sendQuery()` adds a step for the peer with the time it was asked.
- `onHit()` notes the first answer and counts. New means that this peer was the first to bring this torrent to this search
  (`seen`); a torrent that was known and brings more matching files counts as repeated.
- The time also goes into `PeerMeta` as the average of the last searches, so a peer has a place before the next search.

**An answer does not say which search it belongs to.** The plugin finds out by comparing words. The map counts an answer only
where that comparison matched. With two searches at once that have words in common an answer can count for both, as it does
in the results.

Snapshot: node `kind` peer; `state` gave results, nothing new, nothing yet; `size` = torrents, `extra`: files, version,
`gotInfo`. Figures: DHT nodes, links of at most 30, own port reachable.

## Limits and honesty

- **A peer without results sends nothing.** Slow, empty and broken look the same, so the text is `nothing yet` and later
  `gave nothing`, never `failed`.
- The time contains the peer's own search in its index, not only the way there. The axis says `time to the first result`.
- The adult filter drops answers before they are counted. The map then shows fewer than the peer sent.
- Of the DHT there is only a number, and which peers are linked to each other is not known.
- OctoMX has no index of its own to offer. The view says so in the summary line, because people wonder why nobody asks them.

## Tests

`tests/overlay` with `rats_node` pairs: two peers with overlapping torrents; one that never answers; one that comes during
the search; two searches with a word in common; a claim of a billion torrents.

## Open questions

1. Rats and OctoMX look alike in pane 1. Is it better to use the same rings for both? Proposal: yes, the same painter with
   another meaning of distance.

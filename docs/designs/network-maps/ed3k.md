# Network map: ed3k

Status: built (24 December 2026). Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![ed3k](mockups/ed3k.png)

All data in the picture is invented. It is the mockup the map was built from; the words differ here and there.

The network is experimental ([src/net/ed3k](../../../src/net/ed3k)), and this map also serves those who test it.

## What it answers

- Can others reach this computer, or only through relays?
- Is the routing table filled and alive?
- Are my files published, and where does it stick?

## The panes

1. **Open connections by purpose:** nodes above, relays at the left, the index node at the right, file transfers below. A
   dashed ring around you says that the router lets nobody in. A user reached through a relay hangs on that relay by a dotted
   line.
2. **Routing table** by bits shared with the own routing ID, up to 10 nodes each: checked, check due, failed.
3. **Your files on the network:** files read for their hash, places published, words published.
4. **Connections,** the list.

## In the tab

Pane 4 is the list of the tab. It also has the nodes the user added that have no connection. The other nodes of the routing
table are no rows. Above the list are `Add` (a node by its link, new), `Remove`, and `Import` for `.ed3knod` files. All of this
works without the panes. See [tabs.md](tabs.md).

A node added or removed here is kept in the setting `ed3k/nodes`, as `Add Link...` does it. Before, `Add` only told the running
node: the row came with the next event, and the node was gone after a restart, or at once while the network was off. Now
`serversChanged()` comes with the change, also while the network is off.

## Where the data comes from

What a node, a state and a figure mean is in [ed3k_map.h](../../../src/api/mx/maps/ed3k_map.h). The plugin makes the map in
[ed3k_map.cpp](../../../src/net/ed3k/ed3k_map.cpp), the view is [view_ed3k.cpp](../../../src/ui/pages/maps/view_ed3k.cpp).

| On the screen | Source in the code |
|---|---|
| Reachability | `Node::nat()`, `sourceReachable()`, `testsWithoutProbe()` in [ed3k_node.h](../../../src/net/ed3k/ed3k_node.h) |
| Relays, index nodes, nodes, visitors | `Node::sessionMap()`: `relayForUs`, `leafOfOurs`, the abilities in `hello` |
| File transfers and their names | The sources of the downloads (`FileValues::sources`, `Wanted::name`), `Uploads::peers()` |
| The relay that introduced a peer | `Session::helper` |
| Answer time | `Session::answerMs` |
| The routing table | `Kad::tableRows()` in [ed3k_kad.h](../../../src/net/ed3k/ed3k_kad.h) |
| Files read for their hash | `ShareIndex::files()`, `waiting()` in [ed3k_share.h](../../../src/net/ed3k/ed3k_share.h) |
| Places and words: done, waiting, failed, no room | `Publisher::sourceCounts()`, `wordCounts()` |
| Work for others | `Kad::records()`, `Node::relayedLeaves()`, `Kad::answersLastMinute()` |

## What the engine notes for it

- **The time of the last check** (`Kad::Entry::checked`). `Entry::verified` is not that time: the program also moves it to
  spread the next checks.
- **Who introduced a peer** (`Session::helper`), on both sides: where the own dial asked a relay, and where a relay announced a
  peer that then connected within a minute.
- **The answer time,** from `KadRequest` and `Relay` only. A `Punch` and a `ReachTest` are answered after a third node was
  asked, so their time says nothing about this one. No ping is sent for it.
- **`failed` and `full` of a word.** `failed` was noted for places only. A word is `full` when no node stored it and at least
  one said `FULL`; the pane shows it as `no room` and not as failed. This is not written to `publish.dat`: after a restart such a
  word counts as done until it is stored again (within a week).

A word that more than 256 files have counts once for every 256 of them, because that is how it is stored.

Snapshot: node `kind` relay, index node, user, leaf we relay for, router (`node` on the screen), other (`visitor`: connected
and none of these). One connection can be several of them; the order above decides, and `extra.roles` has all. `place` = the
first 8 bytes of the routing ID xor the own one, for the nodes of the table only: pane 1 takes the place of a dot from the
node's ID. For the table: `state` checked, due (60 minutes after the last check), failed. Entries without an open connection
are nodes too, so pane 1 shows only those with `extra.open`. There are no counters: no pane has a chart over time.

**Who can reach this computer** has four answers, not two: not known yet, yes, not confirmed yet (yellow ring), no (red ring:
every way out gets a port of its own, or a reach test brought no answer). In the last case and without a relay no place of a
file is published, and the pane says so.

**When this computer is a router itself** (`actsAsRouter()`) or an index node, the ring is gone and pane 3 gets three more
lines: records kept for others, users relayed (of 16, an index node 200), answers in the last minute.

## Limits and honesty

- An ed3k connection through a relay does not run through it. The relay introduces both sides, then they talk directly. The
  dotted line means `introduced by`, and the legend and the list say so.
- A file transfer is named only to the user of this computer. Its name comes from the own downloads and shares.
- The draft of the protocol changes. The view uses the words of the program and not the numbers of the specification.

## Tests

[tst_ed3k_map.cpp](../../../tests/ed3k/tst_ed3k_map.cpp), the real plugin: a leaf behind a closed router with two relays and a
file through one of them; one that becomes reachable and back; a router that keeps records; a store answered `FULL`; a table
with due and failed nodes; the own routing ID changes and every node is placed again; reading the map sends no packet and gives
the same map twice; an added node has its row at once.

[tst_map_ed3k.cpp](../../../tests/ui/tst_map_ed3k.cpp), the view with the demo: panes, list, words, clicks, hidden addresses,
every scale and theme, 2,000 nodes.

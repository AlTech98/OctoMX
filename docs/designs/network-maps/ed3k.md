# Network map: ed3k

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![ed3k](mockups/ed3k.png)

All data in the picture is invented.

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

Pane 4 is the list of the tab. It also has the nodes the user added that have no connection. Above it are `Add` (a node by its
link, new), `Remove`, and `Import` for `.ed3knod` files. All of this works without the panes. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| Reachability | `Node::nat()`, `openEvidence()`, `sourceReachable()` in [ed3k_node.h](../../../src/net/ed3k/ed3k_node.h) | Yes |
| Relays that hold a place for us | `Node::relays()`, `Session::relayForUs` | Yes |
| Index nodes | `Kad::indexNodes()` in [ed3k_kad.h](../../../src/net/ed3k/ed3k_kad.h) | Yes |
| All open connections with program and age | `Session` (`hello`, `since`, `lastUse`); only their number can be asked | An accessor is needed |
| The routing table with failures and the time of the last check | `Kad::Entry`; the only list is `tableForTests()`, without them | An accessor is needed |
| Files read for their hash | `ShareIndex::files()`, `waiting()` in [ed3k_share.h](../../../src/net/ed3k/ed3k_share.h) | Yes |
| Places and words published, waiting, failed | `Publisher::m_sources`, `m_words` (`out`, `due`, `failed`) | An accessor is needed |
| Not kept because a node is full | A word answered `FULL` counts as published (the protocol wants it so), and nothing says it was full | **New** |
| How a peer was reached (directly, punched, through which relay) | `PeerDial` knows it and forgets it | **New** |
| Answer time | Nothing | **New** |

## New code

All of it only reads or notes something:

- `Node::sessions(...)` as a list, `Kad::entries()`, `Publisher::counts()`.
- `Session::reachedBy` (direct, punched) and the ID of the relay that helped, set where a dial ends.
- `Session::answerMs`: the time from a request to its answer, taken in `Node::request()`. It is a little more than a ping,
  and no ping has to be sent.
- `Publisher::Item::full` beside `failed`: the last answer was `FULL`. The pane shows such words in a colour of their own,
  not as failed.

Snapshot: node `kind` router, relay, index node, user, leaf we relay for. One connection can be several of them; the order
relay, index node, user, router decides, and `extra.roles` has all. `place` = the first 8 bytes of the routing ID xor the own
one. For the table: `state` checked, due (60 minutes after the last check), failed. Entries without an open connection are
nodes too, so pane 1 shows only those with `extra.open`.

**When this computer is a router itself** (`actsAsRouter()`), the ring is gone and pane 3 gets three more lines: records kept
for others, users relayed (of 16), answers in the last minute.

## Limits and honesty

- An ed3k connection through a relay does not run through it. The relay introduces both sides, then they talk directly. The
  dotted line means `introduced by`, and the legend says so. The mockup's list says `opened through relay 1`, which is right.
- A file transfer is named only to the user of this computer. Its name comes from the own downloads and shares.
- The draft of the protocol changes. The view uses the words of the program and not the numbers of the specification.

## Tests

`tests/ed3k`: a leaf behind a closed router with two relays; one that becomes reachable and back; a router that keeps
records; a store answered `FULL`; a table with due and failed nodes; the own routing ID changes and every node is placed
again.

## Open questions

1. Is this map worth its work while the network is experimental? Pane 2 and 3 are cheap and help testers. Pane 1 needs most
   of the new code. Proposal: panes 2 to 4 first.

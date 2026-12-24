# Network map: Kad

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![Kad](mockups/kad.png)

All data in the picture is invented.

## What it answers

- Is my contact table healthy, and how much of it is known to be alive?
- Why did a search find little: were few nodes reached, or did they have nothing?
- What is Kad doing right now: searching, publishing, checking the firewall?

## The panes

1. **Contacts,** the list: ID, bits shared with the own ID, address, version, known for how long.
2. **Routing table.** One column for each zone, from far away to close to the own ID, with up to 10 contacts in it. The
   colour is the age class eMule uses: over 2 hours, over 1 hour, under 1 hour, not checked, no answer.
3. **Running lookups,** the list: kind, what for, nodes asked, answers, results. A click chooses the lookup of pane 4.
4. **The path of a lookup.** Across: time. Up: bits a node shares with the target. A line goes from the node that named
   another one to the node it named. A good lookup climbs steeply and ends in nodes that give results.

This is the view closest to eMule's, and the one that explains the network best.

## In the tab

Pane 1 is the list of the tab. The bootstrap nodes stand in it with the kind `bootstrap`, and only they can be edited and
removed. `Connect` on a row asks that node, as today. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| Contacts with ID, distance, address, version, `created`, `type`, `ipVerified` | `RoutingTable::all()`, `Contact` in [kad_routing.h](../../../src/net/ed2k/kad/kad_routing.h) | Yes |
| Which zone a contact is in | `RoutingTable::Zone` (level, index, bin) is private | A read-only `zones()` is needed |
| Number of zones, estimated users, firewall state, buddy | `zoneCount()`, `estimateUsers()`, `KadNode::firewallInfo()`, `hasBuddy()` | Yes |
| Running lookups with target, answers, requests | `KadNode::m_lookups`, `Lookup` in [kad_search.h](../../../src/net/ed2k/kad/kad_search.h) | Yes, an accessor is needed |
| Who named whom, and when | Nothing: `Lookup` keeps the nodes, not where they came from | **New** |
| Packets in and out, answers given to others, publishing | `KadCounters` in [kad_node.h](../../../src/net/ed2k/kad/kad_node.h) | Yes |

## New code

**`LookupTrace`,** a list of `MapStep` a `Lookup` fills when it has one (a null pointer else). Five places:

| Where | What is noted |
|---|---|
| `Lookup::start()` | The first nodes, from our own table (`from` empty) |
| `Lookup::sendRequest()` | Asked, and when |
| `Lookup::processResponse()` | The sender answered; the nodes it named and we took, with the sender as `from` |
| `lookupReached()` | The search or store request itself went to this node |
| `KadNode::onSearchRes()`, `onPublishRes()` | Results of this node, or that it stored the record |

Only the **first** node that names another counts as `from`. `processResponse()` ignores a node it knows already, so this
follows by itself.

A trace is made for the user's keyword searches always, for all other lookups only while the view is open. A lookup that
ended stays for the limits given in the shared design. `kind` is `LookupType`; the window has a text for each (`Search`,
`Find sources`, `Publish file`, `Publish word`, `Find buddy`, `Firewall test`, `Look around`).

States of a step: heard of, asked, answered, gave results, silent. There is no message for "no answer", so a node is `silent`
when it was asked over 10 seconds ago or the lookup ended. The mockup calls this `no answer`, which is right too.

**`RoutingTable::zones()`** returns level, the first 4 bytes of the index, and the contacts of each leaf from far to near.

Snapshot: node `kind` contact, `state` = `Contact::type`, `place` = the first 8 bytes of `distance`, `extra`: `version`,
`tcpPort`, `verified`, `zone`. Figures: contacts, zones, users, firewall state TCP and UDP, buddy yes or no, files and words
published, records stored for others.

## Limits and honesty

- The table can hold 5,000 contacts, usually about a thousand. Over 2,000 the closest ones are shown, and the routing table
  pane works from the zone counts and stays complete.
- `estimateUsers()` is an estimate and says `about`.
- What others search for passes through this node (`onSearchKeyReq`) as hashes. The map shows only how many.
- The subject of a publishing lookup is one of the user's own words or files. It is shown to the user only.

## Tests

In `tests/ed2k/tst_kad.cpp`, which has nodes on the loopback already: a lookup over nodes that name each other gives exactly
these links; an answer nobody asked for adds none; the limits of 500 steps; a lookup without a trace costs nothing; zones
after a split and a merge; no packet while the map is read.

## Open questions

1. Should the first pane also show contacts as a picture (dots by distance and age, as eMule's graph)? The routing table says
   the same more clearly.
2. Time or rounds across in pane 4? Time shows slow nodes, rounds are easier to read. Proposal: time.

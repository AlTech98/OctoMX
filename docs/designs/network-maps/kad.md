# Network map: Kad

Status: built. Overview: [README.md](README.md). What all maps share: [shared-design.md](shared-design.md).

![Kad](mockups/kad.png)

All data in the picture is invented. It is the first sketch: the panes are arranged differently now ([In the tab](#in-the-tab)).

## What it answers

- Is my contact table healthy, and how much of it is known to be alive?
- Why did a search find little: were few nodes reached, or did they have nothing?
- What is Kad doing right now: searching, publishing, checking the firewall?

## The panes

1. **Contacts,** the list: ID, kind, bits shared with the own ID, address, version, known for how long, since when it is in
   the table, last answer.
2. **Routing table.** One column for each zone, the closest to the own ID at the left, with up to 10 contacts in it, the longest
   known at the bottom. The colour is the age class eMule uses: over 2 hours, over 1 hour, under 1 hour, not checked, no answer.
   The last two have a shape of their own as well where the squares are at least 5 pixels large; in a small window only the
   colour tells them. A free place stays empty, with lines at 5 and 10 contacts. Above the columns stands the tree of the zones,
   with the way to the own ID marked. It is left out when the pane is too low for it.
3. **Lookups,** the list: kind, what for, nodes asked, answers, results, running or ended. A click chooses the lookup of pane 4.
   Without a choice pane 4 shows the newest search of the user, else the newest lookup with a path.
4. **The path of a lookup.** Across: time. Up: bits a node shares with the target. A line goes from the node that named
   another one to the node it named. A good lookup climbs steeply and ends in nodes that give results. A node stands where it
   answered, so slow ones are far to the right. A dashed line says from where on a node is close enough to be asked for results
   or to store something. Its words stand where the fewest dots are.

This is the view closest to eMule's, and the one that explains the network best.

## In the tab

Pane 1 is the list of the tab, over the full width at the bottom. Above it are pane 2 with pane 3 under it at the left, and pane
4 at the right over the full height. The bootstrap nodes stand in the list with the kind `Bootstrap node`, and only they can be
edited and removed. The header adds the estimated users and the entries stored for others to the state of the network. `Connect`
on a row asks that node, as before; it is offered for the bootstrap nodes and the 40 closest contacts, which are the rows of
`servers()`. `Copy ID` copies the whole ID. With `Hide Addresses` on, the view hides the IDs as well as the addresses, in the
list and in the tool tips, and `Copy ID` is off.

The panes get their sizes at the first map after they are on the screen: sizes given before are lost. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code |
|---|---|
| Contacts with ID, distance, address, version, `created`, `type`, `ipVerified` | `RoutingTable::all()`, `Contact` in [kad_routing.h](../../../src/net/ed2k/kad/kad_routing.h) |
| Last answer | `Contact::heard`, new: set where the contact's own hello is taken |
| The zones | `RoutingTable::zones()`, new, read-only: level, first 32 bits, contacts, when a random lookup is due |
| Estimated users, entries kept for others | `KadNode::estimatedUsers()`, `KadIndex` |
| Firewall state, buddy, files published, requests answered | Not in the map: the state line of the tab has them already |
| Lookups with target, answers, requests | `KadNode::m_lookups`, `Lookup` in [kad_search.h](../../../src/net/ed2k/kad/kad_search.h) |
| Who named whom, and when | `LookupTrace` in [kad_trace.h](../../../src/net/ed2k/kad/kad_trace.h), new |

The meaning of `kind`, `state`, `extra` and `figures` is in [kad_map.h](../../../src/api/mx/maps/kad_map.h), the code in
[kad_map.cpp](../../../src/net/ed2k/kad/kad_map.cpp).

**`LookupTrace`** is a list of `MapStep` a `Lookup` fills when it has one (a null pointer else):

| Where | What is noted |
|---|---|
| `KadNode::lookupSendRequest()` | Asked, and when, if the packet really went out (the limit of packets a second can hold it back). A node nobody named came from our own table (`from` empty) |
| `Lookup::processResponse()` | The sender answered; the nodes it named and we took, with the sender as `from` |
| `KadNode::lookupReached()` | The search or store request itself went to this node |
| `KadNode::onSearchRes()`, `onPublishRes()`, `onFindBuddyRes()` | Results of this node, that it stored the record, or that it offers itself as a buddy |

A lookup starts with up to 50 nodes of our own table and asks three of them. The others are steps only once they are asked:
50 dots nobody used would hide the path.

Only the **first** node that names another counts as `from`. `processResponse()` ignores a node it knows already, so this
follows by itself.

A trace is made for the user's keyword searches always, for all other lookups only while the view is open. A lookup that ended
stays for the limits given in the shared design; the oldest one goes first, also when several end in the same second. A search
for two words is two lookups, and each counts. Lookups that were running before the view was opened are in the list without a
path, and pane 4 says so.

States of a step: only named, asked, answered, gave results, silent. There is no message for "no answer", so a node is `silent`
when it was asked over 10 seconds ago or the lookup ended.

Kad has no counters for the charts of the last hour: no pane shows any.

## Limits and honesty

- The table can hold 5,000 contacts, usually some 600 to 1,000. Over 2,000 the closest ones are listed, and the routing table
  pane works from the zone counts and stays complete.
- **How long a contact is known counts from the start of OctoMX.** `nodes.dat` has no times, so after a start every contact is
  `not checked` until it answers, and `over 2 hours` needs two hours of running.
- **The age class falls while a contact is being checked.** The table lowers it by one when it sends the hello and sets it again
  when the answer comes. So a new contact says `no answer` for the moment between, and the tool tip says `no answer yet`.
- A contact is ordered in its column by its age class, so its dot can move when a class changes. The place in a column means
  nothing else.
- `estimateUsers()` is an estimate and says `about`.
- What others search for passes through this node (`onSearchKeyReq`) as hashes. Only their number is seen, within
  `requests answered` of the state line.
- `Results` of a search counts a file once for each node that names it, and only files that match. The Search page shows each file
  once, so its number is lower.
- The subject of a publishing lookup is one of the user's own words or files. It is shown to the user only.

## Tests

- `tests/ed2k/tst_kad_map.cpp` (`kad_map`): a lookup over nodes that name each other gives exactly these links; an answer
  nobody asked for adds none; what is recorded while nobody looks; the limits of steps, runs and contacts; a node that stored a
  file is seen; zones after a split and a merge; the plugin before, during and after its run. **Reading the map sends no packet:**
  20 reads of a node with some 3,000 contacts and a running search leave the number of datagrams, of packets and of lookups as
  they were. One read took 6 ms. The test has one node with a virtual clock and writes the answers of the others itself, so it
  takes less than a second. The network of `tst_kad.cpp` takes six minutes.
- `tests/ui/tst_map_kad.cpp` (`ui_tst_map_kad`): the view with the demo core. The list and its columns; every contact and zone is
  drawn; the path of each lookup; the chosen lookup stays chosen; hidden addresses; the network switched off, and pause; the
  shares of the panes; legends that fit at 800, 1024 and 1600 pixels, at 100, 125, 150 and 200 %, in the classic and the light
  theme; 151 zones and 500 steps drawn in under 200 ms each.

`kad_map` and `kad_unit` load a guard that refuses packets to other computers. Build its target `mx_netguard` too when only
single tests are built; without it they run unguarded and only a line of the log says so.

Not tested: the tab with the real Kad network.

## Decided

1. No contacts as a picture in the first pane: the routing table says the same more clearly.
2. Time across in pane 4, not rounds: it shows slow nodes.

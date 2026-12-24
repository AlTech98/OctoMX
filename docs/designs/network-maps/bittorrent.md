# Network map: BitTorrent DHT

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![BitTorrent DHT](mockups/dht.png)

All data in the picture is invented.

## What it answers

- Does the DHT work, and how many nodes does it know?
- What is it looking for right now, and does it get answers?
- How much do others ask of this computer?

## The panes

1. **Nodes by ID.** A ring with the own ID in the middle: the closer a node's ID, the closer the dot. The angle comes from
   the next bits of its ID. Lookup targets are marked at their place.
2. **Nodes per bucket,** by bits shared with the own ID: in use, spare (replacements), free.
3. **Running lookups,** the list: kind, what for, waiting, answers, timeouts, nodes left.
4. **Messages** over the last hour by kind: find node, find peers, announce, ping.

IPv4 and IPv6 have a table each. When both run, two small buttons above pane 1 choose one.

## In the tab

The map has no list of nodes, so the tab brings its own under the panes: the bootstrap routers, the nodes the user added and
the trackers the user added for all public torrents. Above it are `Add`, `Edit` and `Remove`. Pane 3 is a second, smaller list. See [tabs.md](tabs.md).

## Where the data comes from

libtorrent answers with alerts, and the worker reads alerts already ([bt_worker.cpp](../../../src/net/bt/bt_worker.cpp)).

| On the screen | libtorrent | Used today |
|---|---|---|
| Buckets with nodes and replacements, running lookups, the own ID | `post_dht_stats()`, then `dht_stats_alert` for each address family | No |
| ID and address of every live node | `dht_live_nodes(own ID)`, then `dht_live_nodes_alert` | No |
| Messages by kind, in and out | Metrics `dht.dht_ping_in`, `dht_find_node_in`, `dht_get_peers_in`, `dht_announce_peer_in` and the `_out` ones | The session statistics come every 100 ms; only the totals are read |
| Torrents of others stored here | Metric `dht.dht_torrents` | No |
| Replies, dropped queries, send budget | `DhtCounts` in [dht_counts.h](../../../src/api/mx/dht_counts.h) | Yes |

## New code

- The worker gets `setMapWatched(bool)` as a queued call. While it is on: once a second `post_dht_stats()`; when that alert
  is there, `dht_live_nodes()` with the ID it brought. The finished map goes to the main thread as `wDhtCounts()` does today,
  and the plugin sends `mapReady()`.
- About eight more metric indexes beside `m_idxDhtNodes`. They are looked up once and read once a second, not in every one of
  the ten statistics alerts a second.
- A lookup's target is a hash. The worker compares it with its own torrents and shared files and puts the name into
  `subject`. Else the view shows the hash.

Snapshot: node `kind` DHT node, `place` = the first 8 bytes of ID xor own ID, `extra`: `family`. Figures: the buckets as two
lists of numbers for each family, own ID, stored torrents.

A run here is a line of the list only. It has no steps.

## Limits and honesty

- **libtorrent does not say which node led to which,** so there is no path of a lookup as on Kad. Getting it would mean
  reading its DHT log as text, which is slow and changes with each version.
- **How long a node is known is not told either,** and `last_active` of a bucket is never filled in. The colours `over 15
  min` and `newer` of the mockup can only count from the moment the map saw the node first. So the legend says `seen for 15
  min`, and right after opening every node is new. If that is more confusing than useful, all nodes get one colour.
- Only live nodes come with an address. Replacements are a number.
- The first five buckets are larger than the others (128, 64, 32, 16, then 8), so the free places are drawn to the real size
  of each.
- Lookups live for seconds. A list read once a second misses short ones, and the heading says `running now`.
- With I2P only or a proxy the DHT may be off. The view then says why, with the text of the status.

## Tests

`tests/bt/tst_bt_dht.cpp` with `fake_dht.h`: nodes and buckets agree; both families; nothing is posted while nobody watches;
a lookup for an own torrent has its name; closing the session while an alert is on its way.

## Open questions

None. The tab is called `BitTorrent`, because it has the whole network's state and trackers. The captions of the panes say `DHT`.

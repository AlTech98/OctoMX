# Network map: BitTorrent DHT

Status: built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![BitTorrent DHT](mockups/dht.png)

All data in the picture is invented. It is the first draft: what was built differs where this page says so.

## What it answers

- Does the DHT work, and how many nodes does it know?
- What is it looking for right now, and does it get answers?
- How much do others ask of this computer?

## The panes

1. **Nodes by ID.** A ring with the own ID in the middle: the closer a node's ID, the closer the dot. The angle comes from
   the next bits of its ID. Lookup targets are marked at their place, with the number they have in pane 3.
2. **Nodes per bucket,** by bits shared with the own ID: in use, spare (replacements), free. The heights go by the square
   root, so 8 places beside 128 can be read.
3. **Running lookups,** the list: number, kind, what for, waiting, answers, timeouts, nodes left.
4. **Messages** over the last hour by kind, received and sent apart: find peers, find node, announce, ping.

Pane 1 is at the left. At the right, 2 and 4 stand side by side above 3, because the list of the tab takes the lower part of
the window.

**One table for each address libtorrent listens on.** That is usually one for IPv4 and one for IPv6, but a computer with
several connections has more. With more than one, small buttons above pane 1 choose (`IPv4`, `IPv6`, `IPv4 (2)`). Panes 1 to 3
show the chosen one, pane 4 counts them all. A table that never found a node (a virtual adapter) gets no button.

## In the tab

The list has the bootstrap routers, the nodes the user added, the trackers the user added for all public torrents, and then
the nodes of the tables, as [tabs.md](tabs.md#one-list-not-two) says for every network. A click on a dot selects its row, and
a row of the other table brings that table's picture. A node the user added by its IP address is one row with its dot; one
added by name and the routers cannot be matched, so they are not drawn. Trackers are not drawn either. Above the list are
`Add`, `Edit` and `Remove`. Pane 3 is a second, smaller list.

## Where the data comes from

libtorrent answers with alerts, and the worker reads alerts already ([bt_worker.cpp](../../../src/net/bt/bt_worker.cpp)).

| On the screen | libtorrent |
|---|---|
| Buckets with nodes and replacements, running lookups, the own ID | `post_dht_stats()`, then one `dht_stats_alert` for each table |
| ID and address of every live node | `dht_live_nodes(own ID)`, then `dht_live_nodes_alert` |
| Messages by kind | Metrics `dht.dht_ping_in`, `dht_find_node_in`, `dht_get_peers_in`, `dht_announce_peer_in`, and `_out` of all but find node |
| Torrents of others noted here | Metric `dht.dht_torrents` |

Both questions copy what libtorrent has in memory. A test reads the map 300 times in a row and counts the packets.

## The code

- [bt_map.cpp](../../../src/net/bt/bt_map.cpp). `Worker::setMapWatched()` is a queued call. While it is on: once a second
  `post_dht_stats()`, and for each answer `dht_live_nodes()` with the ID it brought. The finished map goes to the main thread
  with `wMap()`, and the plugin sends `mapReady()`. An answer that does not come is asked for again after 5 seconds.
- Nine metric indexes, looked up once and read once a second with the status, not in every one of the ten statistics alerts
  a second.
- A lookup's target is a hash. The worker compares it with its own torrents and shared files and puts the name into
  `subject`. Else the view shows the hash.
- The meaning of `kind`, `extra`, `figures` and the counters: [bittorrent_map.h](../../../src/api/mx/maps/bittorrent_map.h).

A run here is a line of the list only. It has no steps.

## Limits and honesty

- **libtorrent does not say which node led to which,** so there is no path of a lookup as on Kad. Getting it would mean
  reading its DHT log as text, which is slow and changes with each version.
- **An announce is not a kind of lookup.** libtorrent looks for the peers of a torrent and announces to the nodes it found
  when that lookup ends. Both are one lookup with the same name, so the list says `Find peers`.
- **No "find node" is ever sent.** libtorrent asks for nodes with "find peers" messages, also to refresh its table. The chart
  of what was sent has no line for it, and the tool tip says why.
- **How long a node is known is not told either,** and `last_active` of a bucket is never filled in. The two colours count
  from the moment the map saw the node first. So the legend says `seen for 15 min` and `newer`, and right after opening the
  tab for the first time every node is new. The times are kept while the tab is closed; a node that is gone at the next
  reading is forgotten.
- The two answers come a moment apart, so for one reading a bucket can have a node more or less than the ring.
- Only live nodes come with an address. Replacements are a number.
- The first four buckets are larger than the others (128, 64, 32, 16, then 8), so the free places are drawn to the real size
  of each. The last bucket holds everything that is closer still.
- Lookups live for seconds. A list read once a second misses short ones, and the heading says `running now`. At most 20 are
  listed; the heading says of how many.
- With I2P only or a proxy the DHT may be off. The view then says why, with the text of the status.

## Tests

`tests/bt/tst_bt_map.cpp`: a made state with both families and a node two tables share; the limits. With `fake_dht.h`, in a
network namespace of its own: nothing is asked while nobody watches; nodes and buckets agree; 300 readings put nothing on the
network; a lookup for an own torrent has its name; closing the session while an answer is on its way.

`tests/ui/tst_map_bittorrent.cpp`: the view with the demo core.

## Open questions

None. The tab is called `BitTorrent`, because it has the whole network's state and trackers. The captions of the panes say `DHT`.

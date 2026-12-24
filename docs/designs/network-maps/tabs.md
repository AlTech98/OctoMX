# The Networks page: one tab per network

Status: built, without the maps. Overview: [README.md](README.md). What the pictures share:
[shared-design.md](shared-design.md).

**Decided on 24 December 2026:** the tabs `OctoMX Peer Network` and `Other Protocol Networks` go. In their place comes
`Overview` and then one tab for each network. A network's tab has everything about it: its state, its controls, its servers
or peers, and its map. The first design had the maps in a third tab beside the two old ones.

**The rule for this change:** whatever the two old tabs show or do has a place in the new ones. The tables below are the
check list, and the old tabs are removed only when every row of them is done.

## The tabs

```
[Overview][OctoMX][BitTorrent][eD2k][Kad][Gnutella][Soulseek][ed3k][Rats][Web][HTTP][I2P]
```

- The order is fixed. A network that is switched off keeps its tab, because the tab is where it is switched on.
- A small square on each tab has the colour of the network's state, with the colours of today's list (`serverConnected`,
  `serverConnecting`, `serverDisconnected`, `inactiveText`). The tool tip says the state in words. `Overview` has none.
- **HTTP and I2P get their tab when there is something to put in it** ([steps](#steps)). Neither has a row of servers today, so
  until then their line on `Overview` shows as much as the old tabs do.
- **Width:** twelve tabs have 92 pixels each at 1104, and 66 at 800. The strip goes to two rows of six when the widest name
  does not fit. Names of networks are not translated, so only `Overview` differs between languages. `TabStrip` needs both the
  second row and the square.
- The tab shown last is kept by name in the new setting `ui/networksTab`. The old `ui/networksSubTab` (0 or 1) is neither read
  nor written, so an older version finds its own value again. A profile without the new setting starts on `Overview`.

## Overview

```
+--------------------------------------------------------------------------------------+
| (lamp)  Ready                                     Screen Name: moonwalk_40162 [Change]|
|         You can search and download now.          Connection Type                    |
|         I2P: Off                                  (o) primary   ( ) secondary        |
| [Connect] [Disconnect] [Connection Test...]                                          |
+--------------------------------------------------------------------------------------+
| Network          State                                       Closed to others        |
| [x] OctoMX       Connected: 6 peers, 7 users online                                  |
| [x] BitTorrent   DHT: 300 nodes, 1 torrent                   firewalled (UDP open)   |
| [x] eD2k         Connected to Test Server (LowID)                                    |
| [ ] Soulseek     Needs an account                                                    |
+--------------------------------------------------------------------------------------+
```

- The upper part is today's `OctoMX Peer Network` tab, in less height. The two long explanations of the connection types move
  into the tool tips of the radio buttons, which say nearly the same already.
- The list has one row per network, HTTP included. A double click or Enter opens the network's tab. The box in front of
  the name switches the network on or off.
- `Closed to others` has the words of `ReachNote::rowWords`, and the row has its tool tip. `reachNotes()` names only networks
  that are closed, so an empty field does not mean open, and the column never says so. It is empty for eD2k with a LowID and for
  Kad as well, because their state says it already.
- There is no column for the speed. Only eD2k and BitTorrent report one of their own (`NetworkStatus::rateDownBps`), and Kad
  reports that of eD2k. The Bandwidth page has the speeds.
- The menu of a row: `Open Tab`, `Connect`, `Disconnect`, `Enabled`, `Settings...`, `Select All`. With several rows selected it
  acts on all of them, as today.

## A network's tab

```
+--------------------------------------------------------------------------------------+
| (sq) Connected: 631 contacts, firewalled       [x] Enabled [Connect][Disconnect]     |
|                                                [Settings...][Pause]                  |
| [Add...][Remove]                     <- only the buttons this network can use        |
+--------------------------------------------------------------------------------------+
|  the panes of its map                (the file of the network)                       |
+--------------------------------------------------------------------------------------+
|  the list of its servers, peers or indexes                                           |
+--------------------------------------------------------------------------------------+
```

- **The controls never depend on the map.** A tab without a map yet is the header, the buttons and the list, over the full
  height. That is step 1.
- When the window is small, the panes give way first and the list keeps at least five rows. Between them is a splitter
  (`ProportionalSplitter`), so somebody who only wants the list can close the panes.
- The status line has the text of today's network row (`ServerModel::networkRowText()` without the name in brackets), with
  the words about reachability and the same tool tip.
- `Settings...` opens the page of that network: `wpn`, `bt`, `ed2k`, `kad`, `gnutella`, `soulseek`, `ed3k`, `rats`, `web`,
  `http`, `i2p`. This is new, the old tabs had no way there.
- `Pause` is there only when the tab has a map.

### One list, not two

The list of a tab has **all rows `servers(net)` gives today**, and later the nodes of the map as well. A server and a dot that
mean the same thing are one row. For this, `MapNode::id` is the `ServerEntry::id` wherever there is one, so `Connect` and
`Remove` work on a dot without another table. Where this matters:

| Network | Rows that are in `servers()` and not among the map's nodes |
|---|---|
| BitTorrent | Bootstrap routers, nodes the user added, and **trackers the user added for all public torrents** |
| Kad | Bootstrap nodes. The other way round, `servers()` has only the 40 closest contacts and the map up to 2,000 |
| OctoMX | Bootstrap peers that are not linked |
| Gnutella | Remembered ultrapeers without a link |
| ed3k | Nodes the user added that have no connection. Their `id` is the node's ID in hex |

They come first or last in the list with their own word in the column `Kind`, and the map does not draw them.

## Where everything goes

### From `OctoMX Peer Network`

| Today | New place |
|---|---|
| Lamp, headline, detail, with the note that others can hardly reach you | `Overview` |
| `Connect`, `Disconnect` (all networks) | `Overview` |
| `Connection Test...` | `Overview` |
| The I2P line | `Overview`, later also the I2P tab |
| Screen name and `Change` | `Overview` |
| Connection type | `Overview` |
| The fields of the status bar and their tool tips | Unchanged on every tab: they are about the whole program |

### From `Other Protocol Networks`

| Today | New place |
|---|---|
| The row of a network with state and reachability | `Overview`, and the header of its tab |
| The rows below it | The list of its tab |
| `Connect`, `Disconnect` with nothing selected | `Overview` |
| `Connect`, `Disconnect` on a network row | The header of its tab, and the menu on `Overview` |
| `Connect`, `Disconnect` on a server, double click on a server | The list of its tab: button, menu, double click |
| `Stop Attempts` | `Disconnect` in the header. Both call `disconnectNetwork()` today, so `Disconnect` stays enabled while the network is connecting, and its tool tip says that it also stops the attempts |
| `Add`, `Edit`, `Remove`, the Delete key | The tabs of the networks that can do it, see below |
| `Find .MET`, `Import .MET`, `Export .MET` | eD2k. The import of an `.ed3knod` file goes to ed3k |
| `Enabled` in the menu | The header, and the box on `Overview` |
| `View Server Messages` for a network or a server | eD2k and Soulseek, the only ones that send any |
| `Connection Test...` | `Overview` |
| `Select All`, and menus that act on all selected rows | Every list |
| Rows folded away until they are opened | Not needed: each list has one network |

### What each network can do

Today the same nine buttons stand over all networks, also where nothing happens. The core decides what works
(`addServer()`, `removeServer()`, `connectServer()`, `disconnectServer()` of each plugin):

| Network | Add | Remove | Edit | Connect a row | Disconnect a row | Other |
|---|---|---|---|---|---|---|
| OctoMX | A bootstrap peer | A bootstrap peer | Yes | Bootstrap peer | A linked user | |
| BitTorrent | A DHT node, or a tracker for all public torrents | Both | Yes | Asks the node | No | |
| eD2k | A server | Yes | Yes | Leaves the current server and tries this one | Yes | Find, Import, Export, messages |
| Kad | A bootstrap node | Bootstrap nodes only | Yes | Asks the node | No | |
| Gnutella | An ultrapeer | Yes | Yes | Yes | Yes | |
| Soulseek | No | No | No: the server is in Settings | Logs in | Logs out | Messages |
| ed3k | **New:** a node by its `ed3k:node` link | Nodes that were added | No | No | No | Import of `.ed3knod` |
| Rats | No | No | No | No: a linked peer is linked already | Yes | |
| Web | No, see below | A definition the user installed | No | `Switch On` | `Switch Off` | |
| HTTP | No | No | No | No | No | |

- **The window for `Add` no longer asks for the network,** because the tab says it. This drops one thing on purpose: `Edit`
  could move a server to another network. That only ever corrected a wrong choice in the same window.
- The window gets the right port for each network. Today it always starts with 4661, the one of eD2k.
- **`Add` for ed3k** is new for the user. The plugin can do it, and today's window does not offer ed3k. It takes one link, not
  host and port. A link that names a node *list* (`ed3k:nodes`) still goes through Add Link... with its question.
- **`Add` for Web stays out.** The plugin would install a definition from a file or an address, but the window has never
  offered it, and fetching one from an address deserves a question of its own.
- `Remove` on a built-in index would only switch it off, so it is offered for installed definitions only.
- What a network cannot do is not there, instead of being gray. What cannot be done right now is gray.

The table is one small struct per network in the window (`NetworkActions`), not a new call to the plugins: it changes only
when a plugin is changed. A test compares it with this table.

## Scripts, names and other callers

- `selectSubTab()` takes the name of a tab (`overview`, `octomx`, `bittorrent`, `ed2k`, ...). `wpn`, `winmx`, `other`,
  `opennap`, `0` and `1` open `Overview`, so old scripts do not fail. **`octomx` changes its meaning:** it was the first tab and
  is the network's own tab now.
- `expect-subtab networks <number>` takes a name as well.
- The tabs themselves are `subtab_overview`, `subtab_kad`, ..., the list of `Overview` is `networkList`. The buttons of the header are
  `btnNetConnect_<network>`, `btnNetDisconnect_<network>`, `btnNetSettings_<network>`, `btnMapPause_<network>`.
- The buttons keep their object names (`btnConnect`, `btnSrvAdd`, `btnImportMet`, ...). Those that are on several tabs get
  the network at the end (`btnSrvAdd_kad`), and the lists are `serverList_<network>`.
- To change with it: `tools/shots*.sh`, `tools/mac/shots.sh`, `tests/ui/qa1/soak.sh` (`subtab other` with
  `context-menu serverList`), the picture of the page on the website, and [UI_SPEC.md](../../UI_SPEC.md) 8.2.
- The notes for translators in `src/core/diag/diag_rules.cpp` name the old tab. They are corrected when upstream takes the
  change. Until then they would only cause conflicts.

## Code

```
src/ui/pages/networks_page.{h,cpp}            the strip, which tab is shown, the calls other files use
src/ui/pages/networks/overview_tab.{h,cpp}    Overview
src/ui/pages/networks/network_tab.{h,cpp}     header, buttons, splitter and list of one network
src/ui/pages/networks/network_actions.{h,cpp} what each network can do
src/ui/pages/maps/network_view.h              what a network adds: columns, panes (building-a-tab.md)
src/ui/models/network_list_model.{h,cpp}      the rows of Overview
src/ui/models/server_model.{h,cpp}            the rows of one network, no longer a tree
```

`NetworksPage` keeps the functions others call: `importList()`, `viewServerMessages()`, `reachNotes()`, `statusFields()`.
Nothing changes in the core, the plugins or the API for step 1.

What must stay as it is: nothing is refreshed while the page is hidden (`[iss-7]`), reachability is asked at most once a second
(`[fw-ui]`), and only the tab that is shown fills its list.

**Conflicts with upstream.** This replaces most of `networks_page.cpp`, so each upstream change to that file has to be moved
by hand to the new files. Upstream touches it when a network is added or a button changes. The new files keep the names of the
old functions to make this easier.

## Tests

- `tests/ui/tst_network_tabs.cpp`: every row of the tables above. For each network: the buttons that are there, and what each
  one calls, with a core that writes the calls down.
- No row is lost: for every network, the list has each `id` of `servers(net)`.
- `ui/networksTab`: kept, unknown name, a profile with only the old setting, the old setting is not written.
- The strip at 800 and 1104 pixels, at 100 to 200 %, in all languages, with the fit detector.
- To change because they open the old tabs: `tst_uid_wiring`, `tst_fwui`, `tst_uig`, `tst_uih`, `tst_iss3`, `tst_conntest`,
  `tst_set1_colors`, `tst_smoke`, `lang_fit`. What they check stays, only the place differs.

## Steps

1. **The tabs with what is there today,** without a map: `Overview`, OctoMX, BitTorrent, eD2k, Kad, Gnutella, Soulseek, ed3k,
   Rats, Web. The old tabs go in the same step. It can be released alone.
2. The shared part of the maps with Kad and eD2k, and from there the order of the [overview](README.md#order). A map moves
   into a tab that is already there.
3. The I2P tab comes with its charts ([i2p.md](i2p.md)). The HTTP tab comes with its list of servers and the connections used
   to each ([http.md](http.md)). It has no map.

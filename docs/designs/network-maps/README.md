# Network maps: a tab and a picture for every network

Status: built, apart from what the file of a network names as a later step. Written on 23 December 2026, changed on 24 December 2026 (tabs), against 6.13. The branch is
`feature/network-maps`.

## What it is for

The Networks page says `Connected, 1 203 contacts` and nothing more. eMule shows its Kad table and its lookups, and people
learn from it why a search is slow or why nobody finds their files. OctoMX has eleven networks and could show each of them.

The Networks page gets one tab per network, and an `Overview` before them. They replace the tabs `OctoMX Peer Network` and
`Other Protocol Networks` and take over everything these show and do. A network's tab has its state, its controls, its map (a
picture and one to three smaller panes) and a list with the same things in words. HTTP has a tab without a map, because it has
no nodes to show. See [tabs.md](tabs.md).

![Kad](mockups/kad.png)

The pictures in [mockups](mockups) are screenshots of the program with its demo core, taken on 25 December 2026, each tab in
three themes (OctoMX again on 27 December): `kad.png` (classic), `kad-modern-dark.png` and `kad-classic-light.png`, and so on; BitTorrent is `dht`. **All
data in them is invented.** Two kinds are drawings of something this branch does not have: `sources*`, the window of
[http.md](http.md), and `i2p-tunnels-sketch.png`, step 2 of [i2p.md](i2p.md).

To take one again: `octomx --profile <empty folder> --demo-frozen --theme classic --size 1104x700 --script <file>`, with the
lines `page networks`, `subtab kad`, `wait 1500`, `shot <absolute path>.png` and `quit` in the file.

**Not part of it:** a world map of addresses, a picture of the whole network (no node knows it), and changing anything on a
network from the picture, apart from what the lists of the Networks page can do already.

## The files

| File | What is in it | Main picture | New code in the engine |
|---|---|---|---|
| [tabs.md](tabs.md) | The page: `Overview`, the frame of a network's tab, where every old control goes | | None |
| [building-a-tab.md](building-a-tab.md) | For whoever builds a map: the files of a network, how a view works, what to keep to | | |
| [shared-design.md](shared-design.md) | What all maps share: types, core, drawing, rules, tests | | |
| [kad.md](kad.md) | Kad | The routing table and the path of a lookup | Small: a trace of lookups |
| [ed2k.md](ed2k.md) | eD2k servers | Servers by answer time and users | Small: results per server |
| [octomx.md](octomx.md) | The OctoMX network | Users linked to you and users known through others | Small: messages by kind |
| [bittorrent.md](bittorrent.md) | BitTorrent DHT | Nodes by ID around you | Small: two more questions to libtorrent |
| [soulseek.md](soulseek.md) | Soulseek | Who answered a search, and your place in the search tree | Small: a record of the answers |
| [ed3k.md](ed3k.md) | ed3k | Connections by purpose, relays, routing table | Medium: several read-only accessors |
| [gnutella.md](gnutella.md) | Gnutella | Who answered, by distance | Medium: hit records, messages by kind |
| [rats.md](rats.md) | Rats | Peers by time to the first answer | Medium: times per peer |
| [web.md](web.md) | Web indexes | When each index answered | Medium: times and a day of history |
| [http.md](http.md) | The sources of a download, **on the Transfers page**; HTTP | Which source gave which part | Medium: a source map in the download engine |
| [i2p.md](i2p.md) | I2P | Tunnels and known routers over time | Small for the charts, large for the tunnels |

## Order

```
tabs ---> shared part + Kad + eD2k ---> OctoMX, BitTorrent, Soulseek ---> ed3k, Gnutella, Rats, Web
                                  \--> I2P charts ---> I2P tunnels (maybe never)

sources of a download (Transfers page): apart from all this
```

1. **The tabs, without any map.** Everything the page can do today, at its new place. The engine does not change. This comes
   first because every map needs its tab, and because it is useful without them.
2. **The shared part with Kad and eD2k.** Kad is the hardest picture and eD2k the simplest, so the shared part is tried from
   both ends.
3. **OctoMX, BitTorrent, Soulseek.** Little is missing in their engines.
4. **I2P charts,** and with them the I2P tab. The router reports the figures already, once a second. OctoMX reads past them.
5. **ed3k, Gnutella, Rats, Web.** They have to record more while searches run.
6. **The HTTP tab** with its list of servers.

Each step can be released alone. A network whose map is not built yet has its tab without one.

**The sources of a download** ([http.md](http.md)) is a window on the Transfers page and a change of its own, so it does not
belong on this branch.

**No remote control.** The first version of this design also sent the maps to a window that is connected to `octomxd`. That
program is not in 6.14, on which this branch is built, so the part is left out. Times as points in time and rows with a fixed
`id` stay, because they also save work in the window, and they are what a remote control would need later.

## The rules in short

- **A map sends nothing.** No packet goes out because somebody looks at a picture. Unknown stays unknown.
- **It costs almost nothing while nobody looks.** Tables are read only for the network on the screen, once a second.
- **It says only what the engine knows.** Lines that are guessed are not drawn; what was only claimed by others is marked as
  such.
- **What others search for is counted, never shown and never kept.**
- **The list under the picture has everything the picture has,** so nobody needs to tell colours apart.

## Decided

- **One tab per network, which replace the two old tabs** (24 December 2026). See [tabs.md](tabs.md).
- **An `Overview` tab before them** for what belongs to no single network (24 December 2026).
- The picture "which source gave which part" goes on the Transfers page, for every download (23 December 2026). See
  [http.md](http.md).

## Decided with the shared part

Built as proposed; both are easy to change.

1. **Are searches kept for the maps?** A map is most useful for the search just made on the Search page, so the last five of
   each network are kept in memory (never on disk). `Clear` of the search history removes them too. Proposal: yes.
2. **Is `Hide Addresses` on or off at first?** Proposal: off, because the server list shows addresses today, with the switch
   in the menu for people who share a screenshot.

# Network map: I2P

Status: step 1 is built (the charts and the list), step 2 (single tunnels) is not. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![I2P](mockups/i2p.png)

All data in the picture is invented. It shows step 1, what is built.

I2P is not a search network, but people ask about it more than about most networks: why is it slow, and does it work at all?

## What it answers

- Has the router found enough other routers, or is it still starting?
- Are there tunnels, and do they hold? (Which of them belong to my programs: step 2.)
- Who of my I2P contacts is linked?

## The panes

1. **Tunnels** of the own addresses, in and out. Every tunnel is a line of as many boxes as it has routers, and the boxes say
   `?`. **Step 2, not built.**
2. **Tunnels of the router** over the last hour: to you, from you, passed on for others.
3. **Known routers** over the last hour.
4. **Addresses inside I2P,** the list of the tab: `Address`, `Kind`, `Direction`, `State`. Two kinds:
   - `OctoMX user`: a contact of the OctoMX network linked over I2P, with the direction and since when.
   - `Tracker`: a tracker inside I2P from Settings, I2P. The row says only that it is named there: whether it was asked and
     whether it answers is known to the BitTorrent session alone.

   Torrent peers over I2P are not in it. The worker thread of the BitTorrent plugin reads the peers of its sessions and keeps
   only their numbers.

The header has the state, then the number of known routers, `firewalled` or `through a proxy`, and the traffic of the router.
The tool tips of the charts have the numbers of now and what has been passed on since the router started.

## In the tab

The tab came with the charts of step 1. I2P is switched on for torrents and for the
OctoMX network apart, so the header has no box `Enabled`, only `Settings...`. See [tabs.md](tabs.md).

## Where the data comes from

The router is a program of its own ([src/i2p_router/main.cpp](../../../src/i2p_router/main.cpp)). It writes a line every
second, which `readRouter()` in [i2p_router.cpp](../../../src/api/i2p_router.cpp) reads.

| On the screen | Source | There today |
|---|---|---|
| Tunnels in and out, clock | `in=`, `out=`, `clock=`. `in=` and `out=` count all tunnels, those the router keeps for itself included | Read |
| Known routers, tunnels passed on, reachability, traffic | `routers=`, `transit=`, `net=`, `down=`, `up=`, `passed=` | Read (`i2pmap::Figures`) |
| State, error, tunnel settings | `I2pStatus`, `I2pTunnels` in [i2p.h](../../../src/api/mx/i2p.h) | Yes |
| Trackers inside I2P | `i2p/trackers` in the settings | Yes |
| Contacts on the OctoMX network | `I2pNode` in [i2p_node.h](../../../src/net/overlay/i2p_node.h) hands them to `I2p::setMapContacts()` | Connected |
| Torrent peers over I2P | [bt_i2p.h](../../../src/net/bt/bt_i2p.h) has the settings of the session only, no peers | No |
| Each tunnel: which address, direction, length, age, state | Nothing | **New, in the router program** |

## New code

**Step 1, the charts (built).** `readRouter()` reads all figures into `i2pmap::Figures`
([i2p_map.h](../../../src/api/mx/maps/i2p_map.h)), and `MapHub` keeps the hour. The view has panes 2, 3 and 4. No change to the
router program.

I2P is no `Net`: `Net::Unknown` stands for it in `networkMap()` and the other map calls. A new value in `Net` would touch every list of networks in the program and in saved settings for one picture.

![The tunnels, a sketch](mockups/i2p-tunnels-sketch.png)

A sketch of step 2 from before the tabs: the pane of the tunnels is what counts in it, the rows of tabs at the top are gone.

**Step 2, the tunnels.** The router program writes one more line per tunnel, only after it was asked to over its input:

```
tunnel own=1 dir=in hops=3 age=214 state=ok
```

- `own` is a number for the address (torrents, OctoMX network), never the address.
- i2pd has the lists (`TunnelPool::GetInboundTunnelsList()`, `GetOutboundTunnelsList()`), reached through the SAM session of
  each address.
- **No router is named,** not even by a short ID. The boxes say `?` on purpose: which routers a tunnel uses must not be on a
  screen, in a screenshot or in the memory of another program.

## Limits and honesty

- **With the user's own router** (`i2p/ownRouter`) OctoMX speaks SAM only, and SAM has none of these figures. The view shows
  pane 4 and, in place of the charts, the text `Your own router shows its tunnels itself.`
- **A router that just started** has no hour behind it. Until there are two values the charts say `The charts fill while the
  I2P router runs.`
- `passed on` is the traffic of others through this router. People ask about it, so the tool tip of the chart explains it in a
  few words: normal, encrypted, unreadable. The legend has no room for that.
- The number of known routers is no measure of quality above some hundreds. No colour says good or bad.
- `net=firewalled` is common and works. It is not drawn as an error.
- I2P addresses are long. The list shows the first 8 letters; `Copy Address` gives all.
- The list has contacts from a hidden identity. When the OctoMX network runs openly and over I2P at once, the view must not
  put an I2P address beside an open one of the same user. The two lists stay apart, and no row has both. `I2p::networkMap()`
  takes only addresses that end in `.i2p`, whoever hands them over, and the rows have no user's name.

## Tests

- `tests/i2p/tst_i2p_map.cpp`: recorded lines, old ones without the new figures, broken and very long ones; the figures and
  counters of a router that runs, and none after it ended; no open address among the nodes; the own router; reading the map
  tells the router nothing and opens no connection.
- `tests/ui/tst_map_i2p.cpp`: the header, the charts, the list, `Hide Addresses`, `Pause`, no figures yet, the own router, both
  window sizes.

## Open questions

1. Is step 2 worth it? It adds a second message to a program that is kept small on purpose, for a picture full of question
   marks. Proposal: step 1 only, and step 2 when users ask for it.

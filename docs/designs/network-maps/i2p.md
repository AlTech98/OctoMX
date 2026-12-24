# Network map: I2P

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![I2P](mockups/i2p.png)

All data in the picture is invented.

I2P is not a search network, but people ask about it more than about most networks: why is it slow, and does it work at all?

## What it answers

- Has the router found enough other routers, or is it still starting?
- Are there tunnels for my programs, and do they hold?
- Who of my I2P contacts is linked?

## The panes

1. **Tunnels** of the own addresses, in and out. Every tunnel is a line of as many boxes as it has routers, and the boxes say
   `?`.
2. **Tunnels of the router** over the last hour: in, out, passed on for others.
3. **Known routers** over the last hour.
4. **Addresses inside I2P,** the list: whom this program talks to.

## In the tab

The tab comes with the charts of step 1. Until then I2P has its line on `Overview`. I2P is switched on for torrents and for the
OctoMX network apart, so the header has no box `Enabled`, only `Settings...`. See [tabs.md](tabs.md).

## Where the data comes from

The router is a program of its own ([src/i2p_router/main.cpp](../../../src/i2p_router/main.cpp)). It writes a line every
second, which `readRouter()` in [i2p_router.cpp](../../../src/api/i2p_router.cpp) reads.

| On the screen | Source | There today |
|---|---|---|
| Tunnels in and out, clock | `in=`, `out=`, `clock=` | Read |
| Known routers, tunnels passed on, reachability, traffic | `routers=`, `transit=`, `net=`, `down=`, `up=`, `passed=` | **Sent, but not read** |
| State, error, tunnel settings | `I2pStatus`, `I2pTunnels` in [i2p.h](../../../src/api/mx/i2p.h) | Yes |
| Contacts on the OctoMX network | `I2pNode` in [i2p_node.h](../../../src/net/overlay/i2p_node.h) | Yes |
| Torrent peers over I2P | [bt_i2p.h](../../../src/net/bt/bt_i2p.h) | Yes |
| Each tunnel: which address, direction, length, age, state | Nothing | **New, in the router program** |

## New code

**Step 1, the charts.** `readRouter()` reads all figures into a struct `I2pFigures`, and `MapHub` keeps the hour. The view
has panes 2, 3 and 4. No change to the router program.

I2P is no `Net`, so `NetworkService` gets `i2pMap()` beside `networkMap()`. A new value in `Net` would touch every list of networks in the program and in saved settings for one picture.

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
  pane 4 and the text `Your own router shows its tunnels itself.`
- `passed on` is the traffic of others through this router. People ask about it, so the legend explains it in a few words:
  normal, encrypted, unreadable.
- The number of known routers is no measure of quality above some hundreds. No colour says good or bad.
- `net=firewalled` is common and works. It is not drawn as an error.
- I2P addresses are long. The list shows the first 8 letters; `Copy Address` gives all.
- The list has contacts from a hidden identity. When the OctoMX network runs openly and over I2P at once, the view must not
  put an I2P address beside an open one of the same user. The two lists stay apart, and no row has both.

## Tests

`tests/i2p/tst_i2p_router.cpp`: recorded lines, old ones without the new figures, broken and very long ones; the own router;
in `tst_i2p_privacy.cpp`: no row and no tool tip has an open address, and no line of the router has a router's ID.

## Open questions

1. Is step 2 worth it? It adds a second message to a program that is kept small on purpose, for a picture full of question
   marks. Proposal: step 1 only, and step 2 when users ask for it.

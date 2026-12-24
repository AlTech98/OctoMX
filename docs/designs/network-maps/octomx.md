# Network map: the OctoMX network

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![the OctoMX network](mockups/octomx.png)

All data in the picture is invented.

## What it answers

- Who is here, and to whom am I really linked?
- Does my computer take calls from others, or do all links start here?
- Is there traffic, or is the network quiet?

## The panes

1. **Users online.** Inside the dotted line those with a link to you, outside those known through others. The size is the
   number of shared files. Hotlist users have their own colour. The colour of a line says who opened the link, a dotted line
   is a relayed one.
2. **Messages per minute** by kind: presence, room list, rooms, searches, relayed, hash links.
3. **Chat rooms** by users, the joined ones in another colour. A double click joins.
4. **Users,** the list, with the menu of a user as everywhere (Browse, Message, Add to Hotlist, Ignore).

## In the tab

Pane 4 is the list of the tab. It also has the bootstrap peers that are not linked, and there `Connect` and `Remove` work.
For a linked user the menu has `Disconnect` beside the entries of a user. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| Links: address, direction, TCP, UDP or relayed, since when, last heard | `PeerState` in [overlay_plugin_impl.h](../../../src/net/overlay/overlay_plugin_impl.h) | Yes |
| Users: name, files, program, online since, linked or not | `UserInfo`, same file | Yes |
| Rooms and their users | `roomList()`, fed by the room list others publish | Yes |
| Hotlist | `onHotlist()` | Yes |
| Messages by kind | `RatsNode::meter()` counts bytes only | **New** |

## New code

Two arrays of counters, filled in `OverlayPlugin::onTopic()` after the checks of signature and repetition, and in
`publishSigned()`. The kinds are the topics of [PROTOCOL.md](../../../src/net/overlay/PROTOCOL.md): `mx/presence`,
`mx/rooms`, `mx/search`, `mx/relay`, `mx/hashlinks` and all rooms together.

Received counts each message once, although several neighbours bring the same one. That is what a person expects. The bytes
in the bandwidth graph count every copy.

Snapshot: node `kind` user, `state` linked, known through others; `via` stays empty; `size` = files; `inbound`, `transport`,
`since`, `heard` from the link, else from the presence. A link whose hello has not been verified yet has no user, so it is a
node of its own kind, `connecting`.

## Limits and honesty

- **Links between other users are not known** and not drawn. A user outside the line may be one step away or five. Placing
  them further out by a guess would be a lie.
- A user known through others is online because of a presence that comes every 60 seconds. `Last heard` says it, and one who
  is gone without a word stays for up to about two and a half minutes.
- Files, program and `online since` are what the user says.
- The rooms' numbers come from a list members publish, and can be a few minutes old.
- librats knows which neighbours are in the mesh of a topic (`PubSub::mesh_peers()`), but the wrapper does not hand it out.
  It would let the map show how a room is connected. Left out: it needs a new call into librats and explains little to a
  user.
- **While the network runs hidden over I2P,** the map has the hidden identity only. Addresses are the I2P ones, and there are
  no searches. This follows from asking the running node and nothing else, and a test makes sure of it.
- An ignored user stays in the picture, in gray.

## Tests

`tests/overlay`: three nodes in a row, so the first sees the third through the second; a relayed link; an inbound link; a
user who leaves with and without a word; message counts with the same message from two neighbours; the hidden mode shows no
open address (`tests/i2p/tst_i2p_privacy.cpp`).

## Open questions

1. Should names be shown for users known through others too? With 30 users it is readable, with 300 it is not. Proposal:
   Hotlist users always, others when there is room.

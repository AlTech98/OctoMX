# Network map: the OctoMX network

Status: built. The types are in [octomx_map.h](../../../src/api/mx/maps/octomx_map.h), the reader in
[overlay_map.cpp](../../../src/net/overlay/overlay_map.cpp), the view in
[view_octomx.cpp](../../../src/ui/pages/maps/view_octomx.cpp). Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![the OctoMX network](mockups/octomx.png)

All data in the picture is invented.

## What it answers

- Who is here, and to whom am I really linked?
- Does my computer take calls from others, or do all links start here?
- Is there traffic, or is the network quiet?

## The panes

1. **Users online.** Inside the dotted line those with a link to you, outside those known through others. The size is the
   number of shared files. Hotlist users have their own colour. The colour of a line says who opened the link. The line of a
   relayed link has a third colour and is broken: the legend has no broken lines, so the colour is needed as well.
2. **Messages per minute** by kind: presence, room list, rooms, searches, relayed, hash links. The number is the mean of the
   last five minutes, and at least 1 when any came. The tool tip has the exact sums of five minutes and of an hour.
3. **Chat rooms** by users, the joined ones in another colour. A double click joins; on a joined room it opens the room on
   the Chat page. The picture has the 40 largest rooms and all joined ones.
4. **Users,** the list, with the menu of a user as everywhere (Browse, Message, Add to Hotlist, Ignore).

## In the tab

Pane 4 is the list of the tab. It also has the bootstrap peers that are not linked, and there `Connect` and `Remove` work.
For a linked user the menu has `Disconnect` beside the entries of a user. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| Links: address, direction, TCP, UDP, relayed or I2P | `RatsNode::peers()`, as the list of peers had it. The transport of a link can change while it is up | Yes |
| Links: since when, last heard | `PeerState` in [overlay_plugin_impl.h](../../../src/net/overlay/overlay_plugin_impl.h) | Yes |
| Users: name, files, program, online since, linked or not | `UserInfo`, same file | Yes |
| Rooms and their users | `roomList()`, fed by the room list others publish | Yes |
| Hotlist | `onHotlist()` | Yes |
| Messages by kind | `countMessage()` in [overlay_map.cpp](../../../src/net/overlay/overlay_map.cpp); `RatsNode::meter()` counts bytes only | New, built |

## New code

`countMessage()` fills the counters. It is called in `OverlayPlugin::onTopic()` after the checks of signature and repetition,
in `publishSigned()`, and at the three places of `overlay_chat.cpp` that publish without `publishSigned()` (a message of a
room, its topic and its message of the day). The kinds are the topics of [PROTOCOL.md](../../../src/net/overlay/PROTOCOL.md):
`mx/presence`, `mx/rooms`, `mx/search`, `mx/relay`, `mx/hashlinks` and all rooms together.

- Received counts each message once, although several neighbours bring the same one. That is what a person expects. The bytes
  in the bandwidth graph count every copy.
- "Rooms" has the messages of every room that pass through this computer, also of rooms the user is not in.
- Sent counts what this computer wrote itself, not what it passes on. Without a link nothing counts as sent.
- The presences a new link hands over in one go (`pres_sync`) are no messages of the topic and are not counted.
- The open and the hidden identity have counters with names of their own, so the history of one never shows in the other's
  picture. The hidden one has no searches and no hash links.

Snapshot: node `kind` user, connecting or room. A user is `linked` or known through others; `via` stays empty; `size` = files;
`inbound`, `transport`, `since`, `heard` from the link, else from the presence. A link whose hello has not been verified yet
has no user, so it is a node of its own kind, `connecting`. The `id` of a link is the id of its row in the list of peers, a
user known through others has `user:` and the user id, a room `room:` and its id. The place comes from the user id, so a user
stays at the same angle when a link opens or closes. For a relayed link the list says "through another user" in place
of an address.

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
- An open address that somebody announced inside the hidden network is left out of the map.
- An ignored user stays in the picture, in gray.
- More than 2,000 nodes: all links and rooms stay, then the users of the Hotlist, then those with the most files. The picture
  says how many of how many it shows.

## Tests

[tst_octomx_map.cpp](../../../tests/overlay/tst_octomx_map.cpp), with real nodes on this computer: three nodes in a row, so
the first sees the third through the second, with links opened by each side; reading the map 200 times sends nothing; a user
who leaves without a word; message counts, with a repeated and a broken message; a relayed link; a link without a hello; more
users than the limit; the hidden mode shows no open address (with the fake I2P router of `tests/i2p`).

[tst_map_octomx.cpp](../../../tests/ui/tst_map_octomx.cpp), with the demo: picture and list, the menu, rooms, hidden addresses,
Pause, the panes without a map, every scale and theme, 2,000 users.

## Decided

Names: users of the Hotlist and linked ones first, the others when there are at most 100 of them and there is room. Nobody is
nameless for good: the tool tip and the list have every name.

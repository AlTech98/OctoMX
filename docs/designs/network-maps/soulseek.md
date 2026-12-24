# Network map: Soulseek

Status: built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![Soulseek](mockups/soulseek.png)

All data in the picture is invented.

## What it answers

- Who answered my search, and from whom would a download start soon?
- Do the searches of others reach me at all? Without them nobody finds my files.
- Which connections are open, and what for?

## The panes

1. **Who answered** the last search the user made. Across: seconds until the answer, up to 25, or up to 100 when somebody was
   later. Up: the speed the user reports. Colour and shape are the queue: free slot (full), short (ring), 20 or more waiting
   (square). The size is the number of files that fit. A line above has the numbers. The largest dots with a free slot have
   their name beside them.
2. **Your place in the search tree:** the top of the branch, your parent, you, and the server beside it.
3. **Searches of others per second:** passed to you, and those you had files for.

The connections to users are the list of the tab: user, kind, address, who opened it, obfuscated, what for, open for. The top of
the branch has a row there, too, so the list has everything of the tree. Those who answered are in the list only while they are
connected; their files are on the Search page.

## In the tab

The Soulseek server is the first row of the list. `Connect` and `Disconnect` on it log in and out, and `View Server Messages`
opens its messages. Without an account the header says so, and `Settings...` leads to the page for it. See [tabs.md](tabs.md).

## Where the data comes from

The map is made in [slsk_map.cpp](../../../src/net/soulseek/slsk_map.cpp). The meaning of `kind`, `state` and the key names are in
[soulseek_map.h](../../../src/api/mx/maps/soulseek_map.h).

| On the screen | Source in the code |
|---|---|
| Parent, own level, top of the branch, candidates | `m_parent`, `m_level`, `m_root`, `m_candidates` in [slsk_plugin_impl.h](../../../src/net/soulseek/slsk_plugin_impl.h) |
| Speed, slot, queue and files of an answer, and when it came | `mapAnswer()`, called at the end of `onSearchResponse()` |
| Searches passed to us | `m_mapPassed`, counted in the first line of `answerSearch()` |
| Searches we had files for | `AnswerStats::matched` in [slsk_trace.h](../../../src/net/soulseek/slsk_trace.h) |
| Connections: user, kind, direction, since when | `m_links`, `PeerLink` in [slsk_link.h](../../../src/net/soulseek/slsk_link.h) |
| File connections | `SlskSource` and `UploadQueue`: they take the socket away from its `PeerLink`, so `m_links` does not have them |
| Shared folders and files the server was told | `ShareCountsTrace` |

- **A run** is made when the server gets the search, not while the search waits for its turn. It stays when its tab on the Search
  page is closed. Searches a running download makes by itself (wishes) are not recorded.
- **The counter** is in the first line of `answerSearch()`, where all three ways end: from the parent, wrapped by the server,
  and directly from the server. The function returns early when nothing is shared or the pace is reached. A search of our own
  that comes back is not counted.
- **What a connection is for** is worked out from what `PeerLink` knows: the parent; type `D` is a possible parent; type `F` a file
  that is about to start; `answered` brought an answer to us; `brief` was made for an answer of ours; a user with a file in one of
  the two queues; the rest are messages. What the messages were about is not kept.
- **`since`** is the time the connection became usable. It is a point in time noted once: the clocks `PeerLink` has are ages.
- A file connection keeps the `id`, direction and time of its `PeerLink`. They are noted on the socket when it is taken away.

## Limits and honesty

- **Of the tree only three things are known:** the own level, the parent, and the name of the top. The levels between are
  drawn as empty boxes with `not known to us`; many levels are drawn as a few boxes with their numbers in words. OctoMX is a
  leaf and passes nothing on, so there is nothing below.
- When there is no parent the server sends the searches itself, or nothing comes. A sentence under the picture says which. The
  server counts as the sender for a minute after a search from it.
- The speed is what the other program reports, not a measurement. Many report 0; they stand on a line of their own at the
  bottom.
- **One answer of a user counts.** The engine does not even unpack a second one from the same name and address. The same name from
  another address is read, and adds its files to the first dot.
- An answer without any fitting file is not in the picture. The line above counts it.
- A popular search is cut off by the limits of the results list. Later answers are then not read, so nobody knows whether they
  had fitting files. The picture says that it shows those who came first, and how many answers are not in it. Such an answer is
  counted each time it comes.
- **The name of a user who came to us is a claim** until the server's address for that name fits. The list says `name not
  checked`. Most who answer a search stay unchecked, because nothing is done for them.
- File connections are never obfuscated: only messages are. The mockup shows it otherwise.
- `others can reach you` is said after a user connected to our port. When nobody did, nothing is said, because it is not known.
- The words others search for are not in the map. The counter has no text.
- **`Hide Addresses` hides the names of users, too,** also the own one: on Soulseek the name is the ID others reach a user by.
- Most connections of an answer end after less than a minute. The dot stays, and a click on it selects nothing then.

## Tests

- [tst_soulseek_map.cpp](../../../tests/soulseek/tst_soulseek_map.cpp), with `fake_server.h` and `soulseek_node.h`: answers at set
  times; two answers of one user; a full list; a parent that changes its level; no parent; the counter for all three ways; a
  connection the server arranged; file connections; reading the map sends nothing.
- [tst_map_soulseek.cpp](../../../tests/ui/tst_map_soulseek.cpp): the view with the demo core.

## Open questions

1. A click on a user in pane 1: go to that user's rows on the Search page? It would be the most useful action, but the search
   may be closed already. Not built: a click selects the user's connection when there is one.

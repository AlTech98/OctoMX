# HTTP, and the sources of a download

Status: the HTTP tab is built (end of this file). The window is a change of its own (`sources-window`) and is not part of
`feature/network-maps`. Its steps 1 to 4 were reported as built on that branch, which is not in this repository. Overview:
[README.md](README.md). What all maps share: [shared-design.md](shared-design.md).

**Decided on 23 December 2026:** the picture "which source gave which part" is built on the Transfers page, for every
download. HTTP itself has a tab without a map (see the end of this file).

![The window over the Transfers page](mockups/sources.png)

With a source selected, its parts stand out:

![A source selected](mockups/sources-selected.png)

All data in the pictures is invented. Both are also there in the other themes: `sources-modern-dark.png`,
`sources-classic-light.png` and the same with `sources-selected`. The title bar is only drawn, the real one comes from the
system. The first idea, for the Networks page, is [http.png](mockups/http.png).

## What it answers

- Who gives me which part of this file?
- Which source is slow, and does it hold up the rest?
- Did a source that is gone now give much of it?

A file can come from two web servers, eD2k users and a Gnutella user at once. So this belongs to a download and not to a
network.

## What is there already

| Part | Where | Use |
|---|---|---|
| The progress cell as a map of the file: there, partly there, arriving now | [piece_bar.h](../../../src/ui/kit/piece_bar.h), `TransferInfo::pieceMap` | The same 512 fields, coloured by source |
| The sources as rows below an expanded download | `TransferSource` in [types.h](../../../src/api/mx/types.h) | The list of the window, with the same words and the same menu |
| Which bytes a source gave, not checked yet | `SourceSlot::contributed` in [engine_types.h](../../../src/core/engine/engine_types.h) | Read |
| Which source gave a checked part | Known for a moment in `Download::onUnitVerified()` ([download.cpp](../../../src/core/engine/download.cpp)), then only added to `verifiedBytes` | **New:** it is kept |
| A window opened from a download's menu | [torrent_files_window.h](../../../src/ui/dialogs/torrent_files_window.h) | The model for the window |

## How it works for the user

The menu of a download gets `Sources Of This File...`. It opens a window that can stay open beside the page:

1. **The file as a bar,** first byte left, last byte right. Every source has a colour. Parts without a known source are gray,
   missing parts have the background, parts not checked yet have a paler tone of their source, parts that arrive now have the
   colour of the progress cell. A thin line under the bar shows what each source was asked for.
2. **Speed by source** for the last 5 minutes, stacked, in the same colours. It starts when the window is opened.
3. **The sources,** the list: a square in the colour of the source, name, network, status, gave, share of what was received,
   speed, program. Sources that gave nothing have no square. Sources that are gone but gave something stay at the end, with
   the status `gone`.

A click on a part of the bar selects its source, and a click on a source lets its parts stand out. The tool tip of a part
says the range, the source and whether it was checked. The list has no menu of its own yet; the
menu of a source is on its row on the page.

The progress cell of the list stays as it is. At its size more colours would only make it harder to read.

**Colours:** the first six sources by bytes get one each, all others share one, `others`. The mockup uses six existing keys,
which can be told apart in its three themes (`transferComplete`, `graphOverlay`, `graphOutgoingPeers`, `graphPackets`,
`transferConnecting`, `transferBusy`), and the last two pinks are close already. A source keeps its colour while the window
is open. Neighbouring parts have a thin gap between them, so the bar can be read without telling the colours apart.

## Design

As built. The first version of this text had a list of three sources per field, a watch call and a signal; exact ranges and
one plain call turned out to be simpler.

### In the core

```cpp
struct SourceMap {                   // mx/types.h
    struct Giver { QString id, name; Net net; qint64 bytes; bool open; };
    qint64 size, held, checkedBytes, unknown;
    QByteArray fields;               // 512 fields as in pieceMap: 0 missing, 1 not known, n + 2 = givers[n]
    QByteArray fill, checked, asked; // how much of the field is there; all of that checked; who is asked for it now
    QList<Giver> givers;             // the most bytes first; more than 200: the smallest ones together
};
// TransferService
virtual SourceMap sourceMap(const QString &id) const;
virtual void sourceMapLater(const QString &id, QObject *context, LaterAnswer<SourceMap> done);
```

- **Recording always runs,** else the window would be empty when somebody opens it. `GivenMap` (`src/core/engine/given_map.h`)
  keeps the exact ranges and joins neighbours of the same source. At most 50,000 ranges, what comes after that is not known.
- `onUnitVerified()` records from `contributed`, just before that is cleared; `creditWholeFile()` does it for files without
  part hashes. Until then the fields come from `contributed` and are not marked as checked.
- **Nothing is recorded when bytes are lost** (a damaged part, a new part file). The map shows only what is held when it is
  asked for, and what is fetched again is recorded over the old range.
- **Torrents:** libtorrent does not say which peer gave a piece, so the swarm is one source. Pieces from other networks have
  their own. While libtorrent checks the files nothing is credited: those pieces were there before.
- A part file that becomes a file of a torrent takes its ranges along, moved to the file's place in the torrent.
- `giver.name` is the name the row on the page shows. For a web server that is the host.

It is not saved. After a restart the parts from before are gray, and the tool tip says that they came in an earlier session.

### In the window

`src/ui/dialogs/sources_window.{h,cpp}`. It asks for the map when it opens and then after a `transferChanged` of its download,
at most once a second and only while it can be seen. It does not bring the canvas of the shared design (`MapCanvas`): bar and
graph are two small widgets of their own.

The speeds come from `TransferSource::rateBps`, which the page has already. The window keeps 300 values for each source and
nothing in the core.

### In other programs

- **Remote control:** the call `transfers.sourceMap`(id). No watch and no table: the window asks when its download changed,
  which it hears anyway.
- **Demo core:** two downloads with a map, one of them with a source that is gone.

## Privacy

- **Of a web address only the host is shown.** An address can hold a password, a key or a signed link. A test asks for the
  map of such an address.
- Nothing is written to disk or to the log.

## Risks

| Risk | Answer |
|---|---|
| A part is credited to the wrong source | A part several sources gave goes by their bytes in it; tests compare the sum with `verifiedBytes` |
| Recording slows down fast downloads | It runs once for each checked part, not for each packet; measured with `tst_engine_load.cpp` |
| More colours than a person can tell apart | Six and `others`, gaps, the click that lets one source stand out |
| "Slow source" is read as blame | The window shows numbers and gives no verdict |

## Tests

- `tests/engine`: two sources that share a file; a damaged part from one of them; a source that leaves; a file without part
  hashes; a torrent with a piece from HTTP and one from the swarm; restart; the sum of the bytes.
- An address with a password and a key: only the host is in the map (`tst_engine_srcmap.cpp`).
- `tests/ui`: the window with the demo core in all themes and scales; click in bar and list; the download is removed while
  the window is open.
- `tests/remote`: the call, and that every member of the map arrives.

## Steps

1. Recording in the engine with its tests.
2. The window with bar and list.
3. Speed by source.
4. Remote control and demo core. Released together with the window.

None of this needs the network maps, so it can be built before, after or beside them.

## The HTTP tab of the Networks page

Built. HTTP has a tab like every network ([tabs.md](tabs.md)), without a map. Its list has one row per web server that
downloads use now or used in this session. It answers one question the window does not: does a server limit me, or does my own
setting (`http/maxConnectionsPerServer`)?

| Column | What it says |
|---|---|
| Server | The host, with its port when it is not the usual one. `Hide Addresses` hides it |
| Connections | `3 of 4`: open now, of all downloads together, and the most the setting allows (`m_hostActive` in [http_plugin_impl.h](../../../src/net/http/http_plugin_impl.h)) |
| Errors | Requests that failed in this session, of all downloads. Empty when there were none |
| State | See below |

| State | When |
|---|---|
| `Transferring`, `Transferring (no range support)` | A connection is open |
| `..., 2 requests wait for your own limit` | All connections the setting allows are open. This takes two downloads from one server: a single one never asks for more than the setting |
| `..., the server allows no more connections` | It refused one while others worked (429 or 503), and the download keeps to what it got |
| `Server busy, retry in 28 s` | It refused the only one |
| `Connecting...`, `Ready` | The first request about the file; a download is open and asks for nothing |
| `Connection timed out, trying again` | The last error, while a request is repeated |
| `File not found (HTTP 404)` | The last error, and no download uses the server any more |
| `Passed on to another server` | It only sent us on. The server it named has its own row |
| `Not used now` | It gave something earlier |

How it is made:

- **The rows come from `servers()`,** in [http_map.cpp](../../../src/net/http/http_map.cpp). A tab without panes never reads a map,
  so `networkMap()` would have been the longer way. `ServerEntry` has no field for connections: its description has three
  lines, and [http_map.h](../../../src/api/mx/maps/http_map.h) writes and reads them.
- **The plugin counts the errors itself.** `HttpRangeSource::retriesDone()` belongs to one source and is gone with it. Being asked
  to wait is no error.
- `serversChanged()` comes at most once a second, and not at all while nothing happens. Reading the list sends nothing.
- At most 500 servers are remembered, in memory only. The one not used for the longest time goes first.

**Only host and port are kept,** as in the window. The words of an error can hold a whole address (a redirect names its target),
so such an error becomes `Redirect not followed` or `Request failed` here. The row of the download still has the full reason.

What the list does not know:

- The first request about a file (`HEAD`) is not in `Connections`: the limit does not count it either.
- A redirect in the middle of a download counts for the server that sent us on, because its place in the limit is kept.
- Web seeds of torrents are fetched by libtorrent and are not in the list.

Tests: `tests/http/tst_http_map.cpp` and `tests/ui/tst_map_http.cpp`.

## Open questions

1. Should a double click on a download open the window? A double click has a meaning already for finished files. Proposal:
   only the menu.
2. Should the source rows on the page get a small square in the colour of the source? Proposal: no, not while the window is
   closed.

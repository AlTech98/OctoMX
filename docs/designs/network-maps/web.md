# Network map: Web indexes

Status: proposal, nothing is built. Overview: [README.md](README.md). What all maps share:
[shared-design.md](shared-design.md).

![Web indexes](mockups/web.png)

All data in the picture is invented.

## What it answers

- Which index is slow, and which one is down?
- Which of them bring something the others do not have?
- Why was an index not asked?

## The panes

1. **The last search over time.** One line per index: waiting, first results, end. An index that was not asked has its reason
   on the line.
2. **Results** per index: only here, and also elsewhere.
3. **The last day** per index: answered, failed, not used, in steps of 30 minutes.
4. **Indexes,** the list, with a new `Try Now` in the menu of an index that fails.

## In the tab

Pane 4 is the list of the tab. Today's `Connect` and `Disconnect` on an index are called `Switch On` and `Switch Off`, because
that is what they do. `Remove` is there for definitions the user installed. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code | There today |
|---|---|---|
| State, last answer time, failures, waiting until, last number of results | `BackendHealth` in [search_backend.h](../../../src/net/web/search_backend.h) | Yes |
| Asked or not, and why not | `searchable()` and `accepts()` where a search starts, in [web_plugin.cpp](../../../src/net/web/web_plugin.cpp) | The decision is made, the reason is not kept |
| Start of each index, first results, end | `ActiveSearch::started`; `onResults()` and `onFinished()` | The end goes to the log only |
| Results per index | `ActiveSearch::perBackend` | Until the search ends |
| Which indexes had a hit | `SearchHit::indexes` in [types.h](../../../src/api/mx/types.h) | Yes, for the rows of the results |
| The last day | Nothing | **New** |

## New code

- `ActiveSearch` gets a `MapRun` with a step per index: asked, first results, end, number, state, reason. It is moved out in
  `finishSearch()` before the search is deleted.
- `only here` is worked out at the end: the merger ([hit_builder.h](../../../src/net/web/hit_builder.h)) knows for each
  torrent who had it.
- `BackendHealth` gets 48 fields of 30 minutes with two small numbers, answered and failed. In memory only: after a restart
  it starts empty, and the pane says since when it counts.

The reasons for "not asked" are a fixed list: switched off, waiting after a failure, does not know this kind of file, needs
more letters.

Snapshot: node `kind` index; `state` = the health state; `answerMs` = `lastLatencyMs`; `heard` = `lastOk`; `extra`: next try,
last number, last error as `TypedText`, the 48 fields.

## Limits and honesty

- The time contains the whole answer with a retry on a second address of the same index. It is not a ping.
- `Also elsewhere` compares the torrent's hash. An index that gives no hash until its page is opened cannot be compared; its
  results count as `only here` and the tool tip says so.
- An index gets a part of the results limit. A bar at that limit has an open end, because the index may have had more.
- An index that was not used for a day looks empty, not healthy.
- **The view asks no index.** `Try Now` does, because the user pressed it. It calls `probeFailingNow()` with that one index,
  which the plugin uses today when it starts again.
- With a proxy the times are those through the proxy.

## Tests

`tests/web/tst_web.cpp` with its recorded pages: two indexes with one torrent in common; one that fails and one that waits; a
stopped search; the reasons; the fields move on with a clock set by the test.

## Open questions

1. Is it better to keep the last day on disk? It would survive a restart, but it is a record of when the user searched.
   Proposal: no.

# Network map: Web indexes

Status: built. Where this file and the code disagreed, the file was corrected. Overview: [README.md](README.md). What all maps share:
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
3. **The last day** per index: answered, failed, not asked, in steps of 30 minutes. A failure fills the upper half of a field
   only, so it differs from an answer without its colour too. Indexes that are switched off come last.
4. **Indexes,** the list, with a new `Try Now` in the menu of an index that fails.

## In the tab

Pane 4 is the list of the tab. Today's `Connect` and `Disconnect` on an index are called `Switch On` and `Switch Off`, because
that is what they do. `Remove` is there for definitions the user installed. See [tabs.md](tabs.md).

## Where the data comes from

| On the screen | Source in the code |
|---|---|
| State, last answer time, failures, waiting until, last number of results | `BackendHealth` in [search_backend.h](../../../src/net/web/search_backend.h) |
| Asked or not, and why not | `searchable()` and `accepts()` where a search starts, noted by `noteSearch()` |
| When the request left | The signal `SearchBackend::asked()`, from `HttpIndexProvider::startPage()` |
| First results, end | `onResults()` and `onFinished()` |
| Results per index, only here, also elsewhere | The merged results of the search ([hit_builder.h](../../../src/net/web/hit_builder.h)): each has the indexes it came from |
| The last day | `DayFields`, counted in `markOk()` and `markFailed()` |

## The code

- The meaning of the states and the key names: [web_map.h](../../../src/api/mx/maps/web_map.h). The plugin's part:
  [web_map.cpp](../../../src/net/web/web_map.cpp). `web_plugin.cpp` only has calls to it.
- `SearchLog` keeps the user's last 5 searches as `MapRun`s, from the start of a search on, so one that runs is shown as well.
  The view draws the newest. Searches the program makes for a running download are not noted.
- `DayFields` has 48 fields of 30 minutes with two small numbers, answered and failed. It lies beside `BackendHealth` and not in
  it, because switching an index on resets its health. In memory only: after a restart it starts empty, and the caption says
  since when it counts.

The reasons for "not asked" are a fixed list: switched off, waiting after a failure, does not know this kind of file. There is no
"needs more letters": no index has such a limit in the program.

Snapshot: node `kind` index; `state` = answers, fails, off, no answer yet; `answerMs` = `lastLatencyMs`, only while the index
answers, because after a failure it is the time until the failure; `heard` = `lastOk`; `extra`: next try, last number, last error
as `Reason` (a `TypedText` that can be compared), the 48 fields.

## Switch On, Switch Off, Remove, Try Now

- `Switch On` and `Switch Off` are kept in the settings, for built-in and for installed definitions alike.
- `Switch On` on an index that is on already asks it once. It no longer forgets the failures first: before, the next search
  asked the failing index again and waited for it. `Try Now` is the same call (`connectServer()`).
- `Remove` is offered where `ServerEntry::isStatic` is set. That is now only an index the plugin really removes: one the user
  installed and whose file has no other definition. For an index in a file with several, `Remove` only switched it off.

## Limits and honesty

- The time is that of whole answers, page after page. It is not a ping. OctoMX pauses between two requests to one index, so a line
  may begin a little after the search.
- `Also elsewhere` compares the torrent's hash. A result that has only a web address cannot be compared; it counts as `only here`
  and the tool tip says so. A result with neither is not shown by the search either.
- An index gets a part of the results limit. A bar at that limit has an open end, and so has one of an index that said it has
  more pages than OctoMX fetched.
- **The last day is not only the user's searches.** The program asks each index by itself about every 20 minutes to see whether
  it answers. A field without an answer or a failure means that OctoMX was closed, the network or the index was switched off,
  or the index waited after a failure.
- **The view asks no index.** `Try Now` does, because the user pressed it.
- With a proxy the times are those through the proxy.

## Tests

- `tests/web/tst_web_map.cpp`: indexes with one torrent in common; one that fails and one that waits; a stopped search, one out of
  time, an index switched off meanwhile; the reasons; the fields move on with a clock set by the test; reading sends nothing;
  what the four commands above do.
- `tests/ui/tst_map_web.cpp`: the view with the demo core.

## Decided

The last day is not kept on the disk. It would survive a restart, but it is a record of when the user searched.

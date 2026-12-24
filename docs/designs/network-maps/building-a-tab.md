# Building the map of one network

The frame is built: the tabs, `Overview`, each network's header, buttons and list ([tabs.md](tabs.md)), the types, the reader
in the core and the canvas ([shared-design.md](shared-design.md)). A network's map is then a few files of its own. This page
says which, and what to keep to, so that several networks can be built at the same time without meeting in one file.

## The files of a network

`<net>` is the key of the tab: `octomx`, `bittorrent`, `ed2k`, `kad`, `gnutella`, `soulseek`, `ed3k`, `rats`, `web`, `http`, `i2p`.

| File | What goes in |
|---|---|
| `src/api/mx/maps/<net>_map.h` | New: the enums for `kind` and `state` and the key names of `extra`, `figures` and the counters. Shared by plugin, demo and view. Header only, so no CMake change |
| `src/net/<module>/...` | `hasMap()`, `networkMap()`, `mapCounters()`, and where needed `setMapWatched()` and `forgetMapRuns()` of the plugin, best in a new file `<module>_map.cpp`. I2P: `src/api/i2p_map.cpp` |
| `src/ui/pages/maps/view_<net>.cpp` | The `NetworkView`: columns of the list, panes, drawing, extra menu entries |
| `src/mock/maps/demo_<net>.cpp` | The demo's servers, map and history |
| `tests/<module>/tst_<net>_map.cpp` | The plugin's map from a made state, and that reading it sends nothing |
| `tests/ui/tst_map_<net>.cpp` | The view with the demo core |

`tests/ui` finds `tst_map_*.cpp` by itself. The test of the plugin needs one entry in the `CMakeLists.txt` of its folder.

**Not to touch** while several maps are built at once: `translations/*`, the generated text headers, `network_tab.*`,
`overview_tab.*`, `networks_page.*`, `network_actions.*`, `map_canvas.*`, `map_draw.*`, `map_pane.*`, `network_view.*`, `map_hub.*`,
`network_map.*`, `mock_core.cpp` and the files of another network. A helper only one view needs goes into that view. When the frame
has a real fault, say so in the report instead of changing it.

**Translations** of the first eleven maps came in one pass after all of them were in. A new text needs one in every shipped language
(`docs/TRANSLATING.md`); until then `lang_checks` fails. Reuse an existing text where one fits; `NetworksPage::tr("Connect")` keeps its translation.

## How a view works

```cpp
class KadView : public NetworkView {
    QList<RowColumn> columns() const override;                 // the list; columns::name() ... for the usual ones
    QWidget *createPanes(QWidget *parent) override;            // MapPane(caption, MapCanvas) in ProportionalSplitters; addCanvas()
    void showMap(const NetworkMap &, const MapHistory &) override;   // keep them, then refresh() each canvas
    QString headerWords(const NetworkMap &) const override;    // optional, after the state in the header
    void extendMenu(QMenu *, const QList<NetRow> &) override;  // optional, follows kit/selection_menu.h
};
```

- A painter gets the rectangle and a list for its `MapHit`s. A hit with the id of a node selects its row, and the ring around the
  selected one is drawn by the canvas. `MapHit::tip` has everything the dot stands for, in words.
- `createPanes()` is called once, when the tab is shown and the core has a map. `showMap()` is only called while the tab is on the
  screen and not paused.
- `mapdraw`: `dot`, `Labels`, `bars`, `history`, `sizeOf`, `angleOf`. Sizes through `S()`, colours through the colour settings only.
- `MapNode::id` is `ServerEntry::id` wherever there is one: then both are one row.
- Addresses and IDs go through `shownAddress()`, in tool tips too. Texts from outside go through `mapText()` in the plugin.
- An empty map has a sentence instead of a black box (`MapCanvas::setMessage()`); the frame does `... is switched off.` itself. It
  calls `showMessage()` before every `showMap()`.
- HTTP and I2P have a tab because `httpTabReady()` / `i2pTabReady()` in their view says so.

## Rules for the plugin

- `networkMap()` runs on the main thread in a few milliseconds, from memory. It sends nothing, asks nobody and reads no file. State
  that lives in a worker thread is copied there and handed over; `mapReady()` tells when it came.
- Counters always count, as plain numbers. Anything larger is recorded only while `setMapWatched(true)`, apart from the user's own
  last searches (`kMapUserRuns`).
- What others search for is counted and never stored. Nothing of a map goes to the disk or the log.
- Points in time, never ages. The limits of `network_map.h` hold.
- Small hooks in the busy files of upstream, the code in the new file. No tidying of code around it.

## Done means

1. The view shows what the network's design file says, with what the engine really knows. Where the file and the engine disagree, the
   engine is right: correct the file.
2. Screenshots of the demo at 1024x689 and 800x600 looked at, in the classic and the light theme.
3. The tests of this map pass: the two new ones, `tst_network_tabs` and `tst_uig`, and those of the network's module that the hooks
   touch. Name them as build targets (`ninja -C <build> octomx tst_...`); the whole suite is slow and is not run for one map.
4. Committed on the branch of its own. Not pushed, not merged.

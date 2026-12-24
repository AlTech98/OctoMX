# Network maps: the shared design

Status: the shared part is built (types, core, canvas), the maps are not. Building one: [building-a-tab.md](building-a-tab.md). Overview: [README.md](README.md). The page and its tabs: [tabs.md](tabs.md).

## What is there already

| Part | Where | Use |
|---|---|---|
| The Networks page | [networks_page.cpp](../../../src/ui/pages/networks_page.cpp) | Gets a tab per network, each with room for a map |
| One plugin per network, called on the main thread | [plugin.h](../../../src/api/mx/plugin.h) | Gets three calls with defaults |
| `NetworkService`, implemented by `NetworkManager` | [services.h](../../../src/api/mx/services.h), [network_manager.h](../../../src/core/network_manager.h) | Passes the maps on |
| Lists, buttons, colours, scaling | [src/ui/kit](../../../src/ui/kit) | Used as they are |
| A picture from data, with a tool tip and theme colours | [piece_bar.h](../../../src/ui/kit/piece_bar.h), the graphs of the Bandwidth page | The style to follow |

Every plugin except BitTorrent keeps its state on the main thread, so a map can be read there without locks. BitTorrent has a
worker thread and Rats and OctoMX sit on librats, whose peer list can be asked from any thread.

## Two kinds of data

They need different treatment, and mixing them up would be the easiest way to make this slow.

1. **Tables,** what is there now: contacts, servers, users, connections. They can have a thousand rows. Read only while
   somebody looks.
2. **Counters,** how much of something happened: messages by kind, searches of others. A few numbers. They always count, and
   the core notes them every 10 seconds for the last hour. So a chart is full when the view is opened and not an empty box
   that needs an hour.

Beside them there are **runs**: one search or lookup with everybody it asked. The user's own searches are always recorded,
because the map is opened after the search. Lookups the program makes by itself (sources, publishing) are recorded only while
the view is open.

## Types

In a new header `src/api/mx/network_map.h`. One set of types for all networks: ten sets would mean some thirty structs in the
plugin interface, each with its own code to compare. What differs is the
meaning of `kind`, `state` and `extra`. It is written down in the file of each network and becomes an enum and a list of key
names in the header.

```cpp
struct MapNode {                 // one dot of the picture and one row of the list
    QString id;                  // unique in this map, the same as long as the node is there; ServerEntry::id where there is one
    int     kind = 0;            // what it is: per network
    int     state = 0;           // how it is: per network
    QString name;                // a text from outside: plain, at most 200 characters
    QString address;             // empty: not known
    QString via;                 // the node it is known or reached through
    QString transport;           // "tcp", "udp", "relay", "tls"
    bool    inbound = false;
    qint64  since = 0, heard = 0;     // ms since 1970, 0 = not known
    int     answerMs = -1;       // measured by traffic there is anyway
    qint64  size = -1;           // what the size of the dot says: files, torrents, users
    QByteArray place;            // the first 8 bytes of its ID or distance, for pictures ordered by ID
    QVariantMap extra;
};
struct MapStep {                 // one node a run asked or heard of
    QString node, from;          // from: who named it; empty = our own table
    int     state = 0;
    qint64  heardOf = 0, asked = 0, answered = 0;
    int     results = 0;
    QByteArray place;
    QVariantMap extra;
};
struct MapRun {                  // one search or lookup
    QString id;
    int     kind = 0;
    QString subject;             // the search words or the file's name
    QByteArray target;
    qint64  started = 0, ended = 0;
    int     asked = 0, answered = 0, results = 0;
    QList<MapStep> steps;
    int     stepsLeftOut = 0;
};
struct NetworkMap {
    Net     net = Net::Unknown;
    qint64  taken = 0;
    QList<MapNode> nodes;
    QList<MapRun>  runs;
    QVariantMap    figures;      // single numbers of this network
    int     nodesLeftOut = 0;
};
struct MapCounter { QString name; qint64 value = 0; bool level = false; };   // level: a height (nodes), else a sum
struct MapHistory { qint64 from = 0; int stepMs = 10000; QMap<QString, QList<qint64>> values; };
```

**Times are points in time, never ages.** An age changes every second, so every map would count as changed every second
though nothing happened. The window works out `3 min ago` itself.

**Limits:** 2,000 nodes, 5 runs of the user and 20 of the program per network, 500 steps in a run. What is left out is
counted in `...LeftOut` and said in the view (`2 000 of 4 310 shown`). Which nodes stay is up to the network, for example the
closest ones.

## The plugin

```cpp
    // [maps-1] the network map (mx/network_map.h). Every default says: this network has none.
    virtual bool hasMap() const { return false; }
    virtual void setMapWatched(bool on) { Q_UNUSED(on) }
    virtual NetworkMap networkMap() const { return {}; }      // from memory, a few ms at most
    virtual QList<MapCounter> mapCounters() const { return {}; }
    virtual void forgetMapRuns() {}                           // the search history was cleared
signals:
    void mapReady();       // only from a plugin that gets its data later (BitTorrent)
```

`networkMap()` reads what is there. It must not start a lookup, resolve a name, read a file or send a packet.

## The core

`NetworkService` gets the same with defaults, so the demo core and older tests compile:

```cpp
    virtual QList<Net> maps() const { return {}; }
    virtual void watchMaps(const QSet<Net> &nets) { Q_UNUSED(nets) }     // instead of those named before
    virtual NetworkMap networkMap(Net n) const { Q_UNUSED(n) return {}; }
    virtual MapHistory mapHistory(Net n) const { Q_UNUSED(n) return {}; }
signals:
    void networkMapChanged(mx::Net n);
```

`NetworkManager` holds a small class `MapHub` (`src/core/map_hub.{h,cpp}`):

- For each watched network that runs: once a second `networkMap()`, compared with the one before. `networkMapChanged` only
  when something changed. If a read takes longer than 20 ms, that network is read every 5 seconds instead and the log says so
  once.
- For every running network: `mapCounters()` every 10 seconds into a ring of 360 values. With at most 12 counters for 10
  networks that is about 350 KB.
- When a network stops, its nodes go and its history stays with a gap. `SearchService::clearHistory()` calls
  `forgetMapRuns()` everywhere.

I2P is no `Net`. Its map comes from the `I2p` object, and `Net::Unknown` stands for it in these calls, see [i2p.md](i2p.md). The view looks the same to the user.

The local API ([API.md](../../API.md)) gets nothing at first.

## The window

### Files

```
src/ui/pages/maps/network_view.{h,cpp}   what one network adds to its tab: columns, panes, menu entries
src/ui/pages/maps/map_pane.{h,cpp}       one pane: caption and legend above a canvas or a list
src/ui/pages/maps/map_canvas.{h,cpp}     a black pane that is drawn by a function and knows what is where
src/ui/pages/maps/map_draw.{h,cpp}       dots, axes, lines over time, bars, labels that keep out of each other's way
src/ui/pages/maps/view_<network>.cpp     the panes of one network, and the columns its map adds to the list
```

The tab, its header with `Pause`, its buttons and its list are not part of the map: [tabs.md](tabs.md).

### Watching

A tab watches its network only while it is visible: the page is the current one, the tab is the current one, the window is not
minimised. So at most one network is watched, and none on `Overview`. This is the rule of `NetworksPage::refreshStatus()`. `Pause` keeps the picture as it is and stops
watching.

### Drawing

- `MapCanvas` calls a painter with the map and the size, and keeps the picture. It is drawn again when the map, the size, the
  theme or the scale changes and not when the mouse moves. What the mouse is over is drawn on top.
- The painter also gives the areas of what it drew, with the node's `id`. The canvas uses them for tool tips and clicks.
- **No motion.** Nothing flies, pulses or glides. A picture changes once a second at most, and a node stays where it is while
  it is there: its angle comes from its `id` or `place`, never from its row number.
- Labels: the largest and the selected nodes first, a label that would cover another one is left out. The tool tip has every
  name.
- All sizes go through `S()`, all colours through existing keys, so every theme and the user's own colours work:

| Meaning | Colour key |
|---|---|
| Background, text, grid | `colors/graphBackground`, `colors/graphText`, `colors/listGrid` |
| Good, linked, answered | `colors/available` |
| Waiting, checking, you | `colors/transferConnecting` |
| Failed | `colors/transferError` |
| Known only, others | `colors/transferComplete` |
| Not used, silent | `colors/inactiveText` |

- Every state also has a word in the list, and in a picture with three or more states a shape (full, ring, square), because
  green and red look alike to some people.

### Picture and list belong together

A click on a dot selects the row, a double click also puts the keyboard on the list, and a click on a row marks the dot with a ring. The menu is the same in both: what the
tab offers for that kind of node (`Connect`, `Disconnect`, ...), `Copy Address`, `Copy ID`, `Hide Addresses`, `Save Picture...`.
`Hide Addresses` replaces addresses and IDs of others and of the user in the whole view, also in tool tips.

### When there is nothing to show

| State | The view says |
|---|---|
| Network switched off | `Kad is switched off.` The header above has the switch |
| Connecting | The picture with what is there, and the status text of the network |
| Connected, no search yet | `Search for something: the map shows who answers.` |
| The core has no map for it | The tab has its list only, over the full height |

### Settings

`ui/networkMapHideAddresses`. Which tab is shown is kept by the page (`ui/networksTab`, [tabs.md](tabs.md)).

### Texts

About 150 new texts in seven languages. Legends are the problem: a caption and its legend share one line, and German needs
more room than English. When they do not fit, the legend goes to a second line. `tests/ui` checks every view with the fit
detector (`kit/fit_check.h`).

## Demo core

`src/mock/maps/demo_<network>.cpp` gives one map per network with invented data, the same at every start with `--demo-frozen`.
Addresses come from the ranges for documentation (192.0.2.0/24, 198.51.100.0/24, 203.0.113.0/24), names of files are free
works. The screenshots of the documentation are made from it.

## Privacy and safety

- **Nothing on disk.** Maps, runs and history live in memory. Nothing of them goes to the log or into a problem report.
- **Words of others** (their searches on Gnutella, Soulseek, OctoMX, Kad) are counted. The map types have no member that
  could carry them.
- **Names and programs of others** are text from strangers: plain text, 200 characters, control characters removed.
- **Numbers of others** (how many torrents a Rats peer has, how many users a server has) are claims. The size of a dot has an
  upper limit, so a wild claim cannot cover the picture. The tool tip says `says it has`.
- **I2P only:** while the OctoMX network runs hidden, its map shows the hidden identity and its links and nothing of the open
  one.

## Risks

| Risk | Answer |
|---|---|
| The window stutters with a large table | Limits, one read a second, drawing measured in a test, slower reads when one takes over 20 ms |
| A map tells something wrong | Each network's file lists what is known, claimed and not known; tests with a recorded state |
| Counters in hot code cost speed | Plain numbers in memory, no locks, no strings; measured for eD2k and BitTorrent |
| Ten maps to keep working | One set of types and one canvas; a view is one file |

## Tests

- `tests/core/tst_map_hub.cpp` with `fake_plugin.h`: nothing is read while nobody watches; changes only; history with a gap;
  the slow-read rule; `clearHistory`.
- Each network's own tests: a state is made with the module's test means, then `networkMap()` is compared. **One check they
  all have:** no packet leaves while a map is read.
- `tests/ui/tst_map_<network>.cpp`: every view with the demo core at 100, 125, 150 and 200 %, in all themes; click in picture and
  list; `Pause`; `Hide Addresses` leaves no address in any text; empty maps; 2,000 nodes drawn within 30 ms on the test
  machine.

## Steps

The tabs come before all this ([tabs.md](tabs.md#steps)).

1. Types, plugin calls, `MapHub`, demo maps, canvas, Kad and eD2k.
2. The other networks in the order of the [overview](README.md#order).
3. `Save Picture...` and the shapes for colour-blind users, if they did not fit into step 1.

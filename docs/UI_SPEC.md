# WinMX 3.53, UI specification (for the Qt 6 Widgets recreation)

Status: v1, written by task `ui-spec`. Screenshot index: `reference/INDEX.md`.

## 0. How to read this document

* **[obs: file]**, taken from that screenshot (paths are relative to `reference/`). Text in
  `code` quotes is verbatim, including capitalisation, ellipses (`...` = three ASCII dots, which is
  what the original WinMX draws) and odd spacing.
* **(reconstructed)**: not visible in any reference we found; inferred from the original WinMX help texts on
  winmxworld.com, from neighbouring versions (3.31/3.54), or from memory of the client. Treat it as a
  sensible default and keep it easy to change.
* Most screenshots are WinMX 3.54 beta 3/4 or WinMX 3.53 + "WinMX Community Patch". 3.53 and 3.54 share the
  same chrome; the visible differences are listed in §3.2 (Shared Files vs Library). **Target 3.53**
  ("Shared Files" button) unless this spec says otherwise.
* Pixel sizes are at 96 dpi, 8 pt UI font. All colours are `#RRGGBB`.

---------------------------------------------------------------------------------------------------

## 1. Global look

### 1.1 Window

* Single main window, normal resizable top-level window. Default size **800 × 600** (reconstructed;
  screenshots exist at 690, 796, 936 and 1024 px wide, all from users' resized windows). Minimum
  size ≈ 700 × 450 (reconstructed: the fixed 682-px button bands must fit).
* No menu bar, no toolbar widget, no tab widget: everything is rows of buttons.
* The system menu (window icon) is extended, see §6.1.
* Title bar text, **[obs: ref1, web/transfers_buttons_354b4_patched_titlebar.png,
  web/networks_wpn_tab_354b3.png, web/shared_files_page_353.png, web/titlebar_opennap_status.png]**:

  ```
  WinMX v3.53  <Online P=5 S=12 spm=4284>                         primary, no uploads   [ref1]
  WinMX v3.53  <Online 52:39>                                      secondary             [353 shots]
  WinMX v3.54 beta 3 - 1 UL @ 832 B/s  <Online 5:48>               secondary + uploads
  WinMX v3.54 beta 4 - 4 UL @ 22,879 B/s  <Online P=8 S=5 spm=12369>
  WinMX v3.54 beta 4 - 3 UL @ 27,635 B/s  <Online 3:21:59>  <OpenNap: 14 nets online, 1 pending 27911 users ...>
  <OpenNap: 3 nets online, 3 pending 17426 users 11499847 files 514567 gigs>
  ```
  Grammar (original WinMX): `WinMX v<version>` + (if uploads > 0) ` - <n> UL @ <bytes/s with thousands sep> B/s` +
  two spaces + `<state>` + (if any OpenNap net) two spaces + `<OpenNap: <n> nets online, <m> pending
  <users> users <files> files <gigs> gigs>`.
  `<state>` = `<Online P=<primary peers> S=<secondary clients> spm=<searches per minute>>` when
  primary; `<Online h:mm:ss>` / `<Online m:ss>` when secondary (the number is the connected time,
  meaning reconstructed); `<Connecting>` while connecting (from help text); `<Offline>` when
  disconnected (reconstructed).
* Window icon: 16×16 black disc with a gray ring and green `MX` letters (§1.9).

### 1.2 Fonts

* UI font: **Tahoma 8 pt** on XP shots, **MS Sans Serif 8 pt** on 98/2000 shots. Use Tahoma 8 pt
  (fallback: "MS Shell Dlg 2", then any 8-pt sans; on Linux bundle or substitute a Tahoma-metric
  font). Text height 13 px, list row pitch **14 px** (search, chat, channel list; measured in
  web/search_results_322_native.gif and web/chat_room_window.png) or **16 px** in lists that carry
  16×16 icons or progress bars (Library, Transfers).
* Bold variants: chat room header name, "Ready" in the Connection Status box, default (first) item
  in context menus, the news bar text.
* News bar text: bold, ~10-11 pt ("Large font", yellow) **[obs: web/shared_files_page_columns_353.png]**.
* Settings ▸ Appearance has "Change Normal Font...", "Change Dynamic Font...", "Change Large Font...":
  three configurable fonts (normal = UI, dynamic = list/chat text, large = news bar/headers).

### 1.3 Chrome colours and widget styles

The client uses the Windows system colours; the classic (Windows 2000) scheme is the target:

| role | colour | evidence |
|---|---|---|
| face (window, buttons, headers, status bar) | `#D4D0C8` | web/transfers_page_354b3.png, web/search_tabs_hash_expanded_group.png |
| 3-D highlight | `#FFFFFF` | |
| 3-D shadow | `#808080` | |
| 3-D dark shadow | `#404040` | |
| text | `#000000` | |
| disabled text | `#808080` with `#FFFFFF` emboss 1 px down-right (classic) | Retry button in web/transfers_page_354b3.png |
| caption (active) | Win2000 gradient `#0A246A`→`#A6CAF0`, white bold text (just use the platform title bar) | |
| menu highlight | `#0A246A` bg, white text | web/menu_* |

(On Win98 16-bit shots the face is `#C0C0C0`; on XP-themed shots some headers/scrollbars are
`#ECE9D8`. Do not copy those, use `#D4D0C8`.)

Widget styles (all measured on native-pixel shots):

1. **Thin button** (page buttons, top-row buttons, Shared-Files/Library toolbar, sub-tab strip):
   height **21 px**, 1-px raised edge: top+left `#FFFFFF`, bottom+right `#808080`, face `#D4D0C8`.
   Icon 16×16 at x+3, centred vertically; text left-aligned right after the icon (page/top buttons)
   or centred (toolbar buttons without icon / wide buttons). **[obs: web/shared_files_page_columns_353.png
   y=48-68, web/transfers_page_354b3.png]**
2. **Selected thin button** (current page, current sub-tab, current search tab): 1-px *sunken* edge
   (top+left `#808080`, bottom+right `#FFFFFF`), **face `#FFFFFF`**, text black.
   **[obs: Transfers button in web/transfers_page_354b3.png; Shared Files in
   web/shared_files_page_columns_353.png; "WinMX Peer Network" half in ref1]**
3. **Push button** (commands inside pages: Transfers buttons, Search buttons, Connect/Disconnect,
   Change, dialogs): standard Win32 classic 2-px bevel (outer ring: top/left `#FFFFFF`,
   bottom/right `#404040`; inner ring: top/left `#D4D0C8`, bottom/right `#808080`; pressed = inverted
   1-px `#808080` frame + text shifted 1 px; i.e. Qt "Windows" style `PE_PanelButtonCommand`
   with the palette above), height **19 px** on Transfers, 21 px on
   Search, 23 px in dialogs. Text centred. Default button in dialogs has the extra 1-px black frame.
4. **Latched toggle push button** ("Available Files On Top", "Show Full Paths", "Filter",
   "Auto Complete"): when ON it is drawn sunken with the classic 50% dither (`#FFFFFF`/`#D4D0C8`
   checkerboard) face. **[obs: web/search_tabs_hash_expanded_group.png, web/search_idle_354b4_wikipedia.png]**
5. **Sunken field / list frame**: 2-px classic sunken edge (outer `#808080` top-left / `#FFFFFF`
   bottom-right, inner `#404040` top-left / `#D4D0C8` bottom-right).
6. **Group boxes** (Networks page, Settings pages): classic etched frame, caption text inset 8 px.
7. **Combo-like buttons**: the original WinMX uses *push buttons that pop a menu* for most choices
   ("MP3 Audio - Any Bitrate", "Any Connection", "All Available Networks", "Auto Find Sources - 10m",
   "Auto Enter Queue - 100"); in 3.22 the network and connection selectors were real combo boxes
   **[obs: web/search_results_322_native.gif]**. 3.5x: buttons with popup menus whose current item
   has a radio bullet `●` **[obs: web/menu_search_connection_filter.png, web/menu_auto_find_sources.png]**.
8. **Scrollbars**: classic (`#D4D0C8` thumb with bevel, dithered trough).
9. **List view header**: classic header, face `#D4D0C8`, 1-px raised items, height 16-17 px, text
   left-aligned with 4-6 px padding; numeric columns' header text is **right-aligned** (Bytes, Time,
   Bitr..., Freq, Ping, Files, Users). Truncated header text ends with `...` ("Bitr..." is the
   default look because the column is 43 px wide). Columns are resizable and **draggable/reorderable**;
   clicking a header sorts, clicking again reverses. Header persists widths and order.

### 1.4 Main-window layout (all pages share rows A-B and the status bar)

```
+-----------------------------------------------------------------------------------------------+
| [MX] WinMX v3.53  <Online P=5 S=12 spm=4284>                                     [_][□][X]   |  title
+-----------------------------------------------------------------------------------------------+
| ##### news bar (black, yellow bold text) ##### |(o)Ignored |🔧Settings|(?) Help |               |  row A  y=24..44
| [Networks ] [Shared Files] [Chat    ] [Search  ] [Hotlist ] [Transfers] [Bandwidth]            |  row B  y=48..68
|  page content (rows C.. defined per page)                                                     |
| ...                                                                                           |
| status text fields...                                                          \Float/  ◢     |  status bar 20 px
+-----------------------------------------------------------------------------------------------+
```

Measured on web/shared_files_page_columns_353.png (client-area coordinates, x from window left edge
incl. 3-px frame, title bar 18 px):

* Row A (top): y 24-44 (21 px). **News bar** x 5-489 (485 px wide, 2-px sunken border, black inside).
  `Ignored` x 494-554 (61 px), `Settings` 559-619 (61), `Help` 624-685 (62). 5-px gaps.
* 3 px gap.
* Row B (page buttons): y 48-68. Seven thin buttons, **94 px wide, 98 px pitch**, starting x = 3/4:
  `Networks` 4-97, `Shared Files` 102-195, `Chat` 200-293, `Search` 298-391, `Hotlist` 396-489,
  `Transfers` 494-587, `Bandwidth` 592-685.
* Rows A and B are a **fixed 682-px band, left-aligned; they do not stretch** when the window is
  wider [obs: ref1 at 1024 px, web/library_354alpha_tree.png at 936 px]. The remainder of rows A/B is
  plain face colour.
* 5 px gap, then the page area (to the status bar). Page area content is described per page.
* Status bar: 20 px high, face colour, no visible panel bevels; text fields separated by ~2 spaces
  (actually separate 3D-less panes). Right end: the **Float tab** then the size grip.

**News bar** ("mainbar"): in the original this is an embedded HTML control loaded from
`http://www.winmx.com/v353/mainbar/index.html` (black page, white text, refresh 10000 s)
[WB copy]. In practice users saw: black background, **bold yellow `#FFFF00`** text, e.g.
`Patch Operational` [obs: web/shared_files_page_columns_353.png], `WinMX v3.54 beta 4 NOW AVAILABLE
@ www.winmx.com/beta/beta354.html` with the URL in magenta/underlined [obs:
web/networks_wpn_tab_354b3.png], or right-aligned underlined `Currently helping to block flooders`
on gray when patched [obs: web/search_idle_354b4_wikipedia.png]. Ref1 (Wine) shows it white/empty.
Recreate as a QLabel-like rich-text strip: black bg, yellow bold large font, clickable links in
`#FF00FF` underlined; content comes from our app (news/patch status line). Empty = plain black.

**Float tab** [obs: web/library_354alpha_tree.png zoom, ref1]: a small trapezoid "sheet tab" sitting
on the status bar just left of the size grip: ~38×14 px, text `Float` (8 pt), left edge a white
slanted line, right edge and bottom a `#808080` slanted line (the tab narrows downward, like an
upside-down Excel sheet tab). Clicking it detaches the **current page** into its own top-level
window (same content; the page's own window title is the page name, reconstructed) and the tab in
that window reads `Dock`; clicking `Dock` puts it back [help text: winmx-chat-getting_started:
"Down in the bottom right hand corner it should say "Float" and if you click on that to change it to
"Dock" you can make that window smaller"]. While a page is floated, its page button still exists and
brings the floating window to front (reconstructed). Every open chat room, search, browse window can
float/dock (up to 8 chat rooms at once).

### 1.5 Page buttons, top buttons and their behaviour

* Exactly one page button is "selected" (white sunken): plus `Hotlist`, which is an independent
  toggle: it shows/hides the Hotlist side pane docked at the right of the page area (§3.5) and is
  drawn selected while the pane is visible. Clicking any other page button switches the page
  area (QStackedWidget). The selection survives restarts? (reconstructed: start on **Networks**;
  help text: "its the first screen you will see each time you start up").
* `Ignored` opens the floating **Ignored Users** tool window (§5.1).
* `Settings` opens the modeless **Settings** dialog (§7).
* `Help` opens a browser on the help URL (reconstructed; original opened winmx.com help).
* `Chat` the first time per session shows the **WinMX Decentralized Chat** warning (§5.6).

### 1.6 Black list views (the "classic WinMX look")

All data lists (search results, transfers, shared files/library, channel list, chat output and user
list, hotlist, ignored, browse, OpenNap server list) are owner-drawn list/tree views:

* background `#000000`, default text `#FFFFFF`;
* **no grid lines**; rows 14 px (16 px with icons/progress);
* **selection** = full-row background **`#808080`** (gray) with the row's text keeping its own
  colours (not white-on-blue) [obs: web/transfers_page_354b3.png (#808080 measured),
  web/search_results_nonmp3_354.png, web/menu_channel_list_row.png, web/search_group_expanded_selected.png];
  focus rectangle not drawn (reconstructed);
* tree expanders: classic 9×9 `[+]`/`[-]` box (white/light-gray box outline, white glyph) followed by
  a dotted horizontal tree line `···` in gray, drawn at the very left of the File column
  [obs: web/search_results_322_native.gif "⊞···Artist - Song Title.mp3"]; children are drawn with
  dotted vertical/horizontal tree lines `|--` before the name [obs: web/search_tabs_hash_expanded_group.png];
* frame: 2-px sunken edge, header on top (§1.3.9);
* numbers right-aligned, thousands separator from the locale (space in Europe shots `4 388 571`,
  comma in US shots `5,792,882`). Use the locale.
* colours are user-configurable per window in Settings ▸ Appearance (§7.1) and saved in `.clr`
  colour-scheme files. Everything in §2 is the **"Standard Dark Background / Light Text"** default.

### 1.7 Context menus

Standard Win32 popup menus (classic): `#D4D0C8` bg, 1-px raised border, separators etched, first /
default item **bold** where the screenshot shows it (double-click action), submenu arrows `▸`,
radio bullets `●` for the current choice, check marks `✔` for toggles.

#### 1.7.1 Menus of a multiple selection [iss-3, issue #28]

Every list with a multiple selection (downloads with their source rows, uploads, search results, shared
files, browse, hotlist, chat users, channel list, networks, ignored users) follows one rule
(`src/ui/kit/selection_menu.h`; test `tests/ui/tst_iss3.cpp` walks every menu):

1. A right click on a row that is part of the selection keeps the selection (only the current row
   moves); every entry acts on all selected rows. A right click on a row outside the selection selects
   that row alone first.
2. An entry that opens a window opens it once for all rows and applies the result to all: Change
   Destination (one folder chooser, its title says how many, it starts in their common folder or the
   incoming folder; the ones that cannot move are named together), Edit Trackers (one window: the union
   of the trackers with "in n of N" for each, add / remove / replace where it fits, the rows that are no
   torrents skipped and counted in the first line; untouched trackers keep their place and tier order).
   Select Files is about the files of one torrent and works on one row; so is Other Files Of This Torrent
   [bundle-1].
3. A check mark or a radio entry shows the state of all: checked when all have it, no mark when they
   differ (the AFS / AEQ titles then say "(several)"); a click sets it for all.
4. An entry that works on one row only (Open, Open Containing Folder, Preview, Why Is This Slow, Search
   For Alternates / Similar, Browse, Whois, Send Message, Chat, Ping, Rename, Edit, View Server Messages,
   Set Level, Expand) is greyed while more than one row is selected, with the tool tip "Works on one item
   at a time". Copy entries copy all, one per line.
5. Pause and Resume: a selection with paused and running downloads offers both, each for the rows it fits.
6. A download row selected together with its own source rows (Select All with expanded rows): the download
   counts, also when the right click is on a source row. The source menu is shown only when no download
   row is selected; its entries then act on every selected source.
7. Cancel, Clear and Delete File ask once, with the number of items, and act on all.
8. The buttons above the lists and the keys follow the same rule: Delete and the buttons act on the
   selection; the Menu key opens the menu of the selection; Enter (= double-click, the default entry)
   acts on the current row only.
9. A state chosen in a menu shows at once in the list and in the next menu, also while the network still
   applies it (the core reports the row before the call returns); a change the network refuses stays as
   it was and the status line says so.

### 1.8 Sizing/splitters

* Transfers: horizontal splitter between the download half and the upload half (help text: "hover
  the mouse over the main bar just above the Upload buttons and a double arrow will appear").
* Chat room: vertical splitter between output and user list (reconstructed but obvious).
* All list headers resizable/reorderable.

### 1.9 Icons (16×16 unless noted; describe → redraw as pixel art)

Measured from 10× zooms of web/shared_files_page_columns_353.png and web/main_page_buttons_row_native.png.
All have transparent background.

| button | icon |
|---|---|
| app / window | black disc (Ø 14) with 1-px gray `#808080` ring, inside two green `#00FF00` letters "MX" in a blocky 3-px-stroke font; navy corners (= transparency) |
| Networks | beige/gray PC: CRT monitor (gray `#C0C0C0` case, black outline, **teal `#008080` screen** 10×6) on a flat desktop base unit; base front-left has a **green** and a **red** LED pixel pair |
| Shared Files (3.53) | open yellow folder (`#FFFF00` front, olive `#808000` outline/shade) with two white sheets of paper sticking out of the top, slight perspective |
| Library (3.54) | three upright books side by side: magenta `#FF00FF`, cyan/teal, green `#00FF00` spines with black outlines, gray tops |
| Chat | white speech balloon (black outline, gray `#808080` drop shadow right/bottom), tail at bottom centre-left pointing down-left; inside three horizontal **navy `#000080`** text lines of decreasing length |
| Search | magnifying glass: round lens (Ø 8) with cyan `#00FFFF`/white glint and black rim at top-left, handle going down-right drawn in blue `#0000FF` with cyan highlight, black outline |
| Hotlist | "hot list": flames (yellow `#FFFF00` with red `#FF0000` tongues, black outline) on top of a white card (lower third) bearing a row of blue `#0000FF` dashes |
| Transfers | two dark-green `#008000` arrows, thin (1-2 px shaft): left one points **up**, right one points **down**, slightly offset vertically |
| Bandwidth | little area chart: blue `#0000FF` zig-zag line with two peaks across the top, dark-red `#800000` filled band under it, gray `#808080` base area at the bottom, black baseline |
| Ignored | red `#FF0000` "no entry" sign: 2-px circle Ø 14 with a diagonal bar from top-left to bottom-right, no fill |
| Settings | crossed tools: gray/white wrench and hammer heads at the top, handles at the bottom: one **blue `#0000FF`**, one **red `#800000`/`#FF0000`**, black outline |
| Help | yellow `#FFFF00` bold question mark with olive `#808000`/black outline |
| Share Folder | bright green `#00FF00` plus sign, 4-px arms, dark-green `#008000` outline |
| Unshare Folder | bright red `#FF0000` horizontal bar 14×4, dark-red `#800000` outline |
| Refresh | green `#00FF00` circular arrow (≈300°, clockwise, arrowhead top-right), black outline |
| Shared File Types | white page with folded corner, black outline, a blue `#0000FF` "?" in the middle, small red tab at top-left |
| Scan For Media | white page with black outline, magnifier (cyan lens, blue handle) overlapping lower-left, small red mark at left |
| Open New Search | Search magnifier + small yellow 4-point sparkle at top-left |
| search tab | small magnifier |
| List Channels (Chat sub-tab) | chat balloon with a yellow star/flash (reconstructed detail) |
| open channel tab | white square with black `#` |
| Browse window | black binoculars |
| Ignored Users window | the Ignored icon |
| Settings window | the Settings icon |
| tray icon | the app icon (reconstructed: same black/green MX disc) |

---------------------------------------------------------------------------------------------------

### 1.10 Text from outside is shown as it is [iss-13]

File names, paths, nicknames, room names and topics, chat lines, server, tracker and router texts come from
other people and are shown exactly as their characters, everywhere: never as rich text (no picture, link,
table or font size from a name), never as a resource to load, never as an accelerator.
* Every label, message box and tool tip is plain text (an application-wide rule, `ui/kit/plain_text.h`):
  Qt's guess (`Qt::AutoText`) never runs on a text. An ordinary text looks as before; a name that looks like
  HTML shows its `<` and `>`. Every message box is Qt's own box, on macOS too (never the system's alert, which
  Qt would otherwise use for a box whose text does not look like rich text): the same box and the same
  checks on every system. File, colour and font dialogs keep their native forms.
* Tool tips: one function, `mx::ui::tips::show()`, also for the items of Qt's lists and headers (the tip of
  an item comes from the model; a delegate's own `helpEvent()` is never called, and src/ui has none). A line
  of a tip is at most about 80 characters wide (wrapped at a space or after a folder's `/` or `\`, or inside a
  word longer than that); a tip shows at most 2,000 characters and at most 25 lines, then `...`. A file name
  of up to about 80 characters shows on one line as before.
* A name in a tool tip is on one line: a line break, a tab or another control character in it is a space
  (`oneLine()`: file names and paths of search results, transfers, shared files and browsed users, user
  labels, peer clients, room topics, and the full text of an elided cell). The lists themselves draw a name
  on one line: there a line break is not drawn at all, a tab is a wide gap, another control character a box.
* A server's own words in its row and in the network's status line (an eD2k server's refusal, "Refused the
  login: \"...\"") are plain and on one line: a control character in them is a space, and the server and
  network rows of the Networks page are drawn on one line.
* OctoMX's own markup is built from fixed pieces (`mx::ui::RichText`: text, bold, italic, a sized span, a
  line break, a link to an https address or an action word, the whole target matched) and shown in a
  `mx::ui::RichLabel`, whose text can only come from a `RichText` (QLabel's `setText()`, `setNum()` and
  `setTextFormat()` are deleted there: a later outside text does not compile), and in the Setup Wizard's
  page titles. Users: the update box's "Open Download Page" link and the wizard titles. Every text in it is
  escaped; it cannot name a picture, a style sheet or any other resource.
* The chat rooms and server messages (`ChatOutput`) hold plain text only (links are made by OctoMX); the view
  loads no resource and draws no picture, even for markup put into its document past the program.
* A menu entry or a tab named by outside text (favourite rooms, shared folders, room and search tabs) shows a
  `&` as a `&` and has no accelerator (`literalMenuText()`, the tab strip). A `[*]` in a nickname or a server
  name stays in a window title (`literalTitle()`).
* Tray notices: plain title and body. On Linux with a session bus Qt may send a notice to the desktop's
  notification service, which reads the body as markup when it has the `body-markup` capability. OctoMX asks
  the service without waiting, when the tray icon is made and again each time the service gets another owner
  (one question per owner, never one per notice), and sends the body as it is only when the current owner
  has answered without `body-markup`; until then, and when it does not answer at all, the body is escaped (a
  notice never waits). Without a session bus (Qt's own balloon), on Windows and on macOS it goes as it is.
  Cost: on a Linux desktop without a StatusNotifier host, where Qt shows its own balloon, a body with `<`,
  `>` or `&` shows the escaped form (`&amp;`) unless the notification service said that it reads no markup.
* Themes (theme-1): every text of a theme (name, author, description, version, notes, the file names inside
  its archive and the error reasons that quote them or the theme's own words) is first cleaned by
  `themes::plainText()` (line breaks and other white space become one space; control and format characters,
  direction overrides and isolates, invisible fillers and piles of combining marks go; right-to-left text is
  isolated; cut to a length) and then shown the program's one plain way: a `QLabel` (plain by the rule), a
  message box of `SettingsBinder::message()` / `ask()` (plain by its own setting too), `literalMenuText()` in
  the Theme submenus of the tray and of the Settings button, the status bar notice. A theme text never goes
  into a tool tip or a tray notice. Network names keep `oneLine()`: unlike a theme's text, a name is also the
  file that is saved and the cell of the list next to it, so its characters (a joiner inside an emoji, a mark,
  its full length) stay as they are and only what breaks the line goes.
* The source check in `tests/ui/tst_iss13.cpp` refuses new places in src/ui and src/app that would interpret
  outside text; it reads the source without comments, but a `//` or `/*` inside a string or character
  literal (also a raw string) is not a comment. A label's format may only be set to `Qt::PlainText`, spelled
  so on the same line (a variable, a cast, a macro or a call split over two lines is refused), and the
  reviewer's evasions of round 2 are part of its self-test.
* Not covered:
  * a label measured with `heightForWidth()` before it was ever polished parses its text once (the program
    does that only for its own texts; the source check lists the places);
  * the source check reads one line at a time: a call split over two lines (other than a format setter), a
    macro defined outside src/ui and src/app, a `QTextEdit` reached through `auto` from a factory in another
    folder, and a cast of a `RichLabel` to `QLabel` followed by `setText()` are not seen by it.

## 2. Colour table (default "dark background / light text" scheme)

Sampled from native-pixel PNG/GIF screenshots (exact palette values, no anti-aliasing in these
captures).

### 2.1 Generic list colours

| use | colour | evidence |
|---|---|---|
| list background | `#000000` | all |
| default text (file names, user names, numbers, white status) | `#FFFFFF` | web/search_results_322_native.gif |
| selection background | `#808080` | web/transfers_page_354b3.png |
| header / chrome | `#D4D0C8` | |
| **green**, "good" | `#00FF00` | |
| **yellow**, "medium" / in progress | `#FFFF00` | |
| **red**, "bad" / error | `#FF0000` | |
| **orange**, "1 slot free", "% of" partial files in search | `#FF8040` | search_results_322_native.gif, search_ping_column.png |
| light-red (hotlist section headers, chat "part") | `#FF8080` | hotlist_temporary_online.png |
| offline red (hotlist) | `#FF4040` | hotlist_temporary_offline.png |
| pale yellow (temporary hotlist entries, ignored list entries) | `#FFFFCC` | hotlist_temporary_offline.png, ignored_users_window.png |
| progress bar fill | `#0080FF` | transfers_page_354b3.png |
| gray text (inactive) | `#7F7F7F`/`#808080` | chat_room_window.png |

### 2.2 Search result colours [obs: web/search_results_322_native.gif, web/search_status_server_column.png,
web/search_ping_column.png, web/search_tabs_hash_expanded_group.png, web/dialog_file_download_manual_resume.png]

| column/content | rule | colour |
|---|---|---|
| File, Bytes, Time, Freq, User, Ping | normal | `#FFFFFF` |
| Bitrate | ≥ 160 kbps (observed 160, 192, 205, 256, 320) | `#00FF00` |
| Bitrate | 112-128 kbps (observed 112, 128) | `#FFFF00` |
| Bitrate | < 112 (reconstructed: 96, 64 ...) | `#FF0000` |
| Bytes of a *partial* file shared by the source | `25% of 109 878 998` | `#FF8040` |
| Speed (single source) | `Cable`, `DSL`, `T1`, `T3+` | `#00FF00` |
| Speed | `128K ISDN`, `64K ISDN` | `#FFFF00` |
| Speed | `56K`, `33.6K`, `28.8K`, `14.4K`, `Unknown` | `#FF0000` |
| Speed (group row) | `<hi> + <lo>`: hi-speed count green, `+` white, lo-speed count red | |
| Status (single) | free slots ≥ 2: `9 of 12 available` | `#00FF00` |
| Status (single) | exactly 1 free: `1 of 4 available`, `1 of 1 available` | `#FF8040` |
| Status (single) | none free: `8 in queue (0 of 3 available)` | `#FFFFFF` |
| Status (group) | some free: `2 + 0 available users` (count colours like Speed) | green / red / white |
| Status (group) | none free: `14 17 in lowest queues` | `#FFFFFF` |
| whole-row text override: **matches an incomplete local file** | | `#FFFF00` |
| whole-row text override: **can be added to running multi-point download** | | `#80FFFF` |
| whole-row text override: **currently downloading** (this source/file) | | `#004080` |

The three overrides recolour the File/Bytes/Time/Bitrate/Freq/User text of the row; Speed and Status
keep their own colours. The legend row above the list shows them as 30×9 filled swatches with a
1-px black border followed by the label [obs: legend in every search shot]:
`Matches incomplete local file` (`#FFFF00`), `Can be added to running multi-point download`
(`#80FFFF`), `Currently downloading` (`#004080`).

### 2.3 Transfer colours [obs: web/transfers_page_354b3.png, web/transfers_downloads_header_354b4.png,
web/transfers_download_row_progress.png, browse_window_and_transfers.png; strings+colours from the
winmxworld "Transfer screen messages" and "Downloads/Uploads" help pages]

Download/upload rows take their colour from the status:

| status text (verbatim) | colour |
|---|---|
| `Finding sources...` | `#FFFF00` |
| `Waiting for Network Reply...` | `#FFFF00` |
| `Connecting to Remote User` | `#FFFF00` |
| `Waiting for incoming connection...` | `#FFFF00` [obs] |
| `Connected, Negotiating...` | `#FFFFFF` (reconstructed) |
| transferring: progress bar + `49%` in the Status column, file/bytes/K-s text | `#00FF00` [obs] |
| `Complete` | blue (help: "(blue)"; use `#0080FF`) |
| `Remotely Queued <n>` | purple (`#C080FF`, reconstructed shade) |
| `Busy (<n> Users in Queue)` | pink / light purple (`#FF80FF`, reconstructed shade) |
| `Locally Queued` | royal blue (`#4060FF`, reconstructed shade) |
| `Queued` (upload side) | purple |
| `Timed out (Waiting for incoming connection)` | `#FF0000` [obs] |
| `Timed Out (Waiting for Network Reply)` | `#FF0000` |
| `Timed Out (Connecting to Remote User)` | `#FF0000` |
| `Connection Refused` | `#FF0000` |
| `File/User Unavailable` | `#FF0000` |
| `Disconnected` | `#FF0000` |
| `Connection Reset by Peer` | `#FF0000` |
| `Connection Timed Out` | `#FF0000` |
| `Both Users Firewalled` | `#FF0000` |
| `File Mismatch (002/004)` | `#FF0000` |
| `Segment Error` | `#FF0000` |
| `Cancelled` | `#FFFFFF` (reconstructed) |
| `Paused` (not a state of the original WinMX; if needed) | `#FFFFFF` |
| file row of a download that has no live source ("gone red") | `#FF0000` [obs: red file row in web/transfers_page_354b3.png] |
| speed `Unknown`/connection class in Speed column | as Search Speed colours |

Progress cell: inside the Status (uploads) / Bytes (downloads, reconstructed) column a **bar** with a
1-px `#0080FF` outline, filled `#0080FF` from the left to the percentage, the text `49%` centred in
white over it [obs: web/transfers_page_354b3.png, web/transfers_download_row_progress.png `[38%]`].
[ui-i] OctoMX: the bar fills the whole Status column and a download's bar is a map of the file (8.11).

### 2.4 Chat colours [obs: web/settings_appearance_channel_window_colors.png (defaults),
web/chat_room_window.png]

| element | default |
|---|---|
| Channel Background | `#000000` |
| Message Text | `#FFFFFF` |
| Message User Name | `#FFFF00` |
| Action/Emote Text | `#FF00FF` |
| User Join Text | `#80FF00` |
| User Part Text | `#FF8080` |
| Channel MOTD | `#80FFFF` (observed room MOTD body lines in `#80FFFA` cyan and the first MOTD/topic line in blue) |
| Topic Change | `#0000FF` |
| Server Error | `#FF0000` |
| User list: "OpenNap Traffic" / "Other" / "Background" buttons | `#000000` / `#808080` / `#FFFFFF` (labels verbatim; meaning not documented, observed user list is black bg with white names) |
| User list connection colours | `Unk`, `14.4`, `28.8`, `33.6`, `56K` → `#FF0000`; `64K`, `128K` → `#FFFF00`; `Cable`, `DSL`, `T1`, `T3+` → `#00FF00` |
| Input box Background / Text | `#000000` / `#FFFFFF` (observed room had `#4A4A4A` input bg = user scheme) |
| links in chat text | `#0000FF` underlined (observed) |
| "admin flagged" message brackets (host bots) | `#FF0000` name, `>>` red, text gray `#7F7F7F` / white (observed) |

### 2.5 Bandwidth graph [obs: web/settings_appearance_bandwidth_window_colors.png, web/bandwidth_graph_page.png]

| series | incoming graph | outgoing graph |
|---|---|---|
| Background | `#000000` | `#000000` |
| Labels | `#FFFFFF` | `#FFFFFF` |
| Lines (horizontal grid) | `#808080` | `#808080` |
| Uploads | `#FFFF00` | `#FFFF00` |
| Downloads | `#FFFFFF` | `#FFFFFF` |
| WPN Primary | `#FF8000` | `#FF8000` |
| WPN Packets | `#FF00FF` | `#FF00FF` |
| WPN Incoming Sec | `#0080C0` | `#0080C0` |
| WPN Outgoing Sec | `#00FFFF` | `#00FFFF` |
| OpenNap Traffic | `#80FF00` | `#00FF00` |
| Other | `#FF0000` | `#FF0000` |

### 2.6 Other

* OpenNap server rows: connected `Ready (...)` `#00FF00`; connecting/waiting `#FFFF00`; failed /
  not connected `#FF0000` [obs: web/networks_opennap_server_status_colors.png].
* Hotlist: section titles and their rule lines `#FF8080`; temporary entries `#FFFFCC` (white in
  3.54b3 shot); online `#00FF00`; offline `#FF4040`.
* Ignored list entries `#FFFFCC`.
* Connection-status indicator: black box, lamp green `#00FF00` (+1-px `#008000` rim), yellow
  `#FFFF00`, red `#FF0000` (red reconstructed).
* Library (3.54): incomplete files red `#FF0000` with `N% of <size>`; video bitrate `1500 / 192`
  first number green/yellow/red by quality, audio part coloured like Search bitrate.

---------------------------------------------------------------------------------------------------

## 3. Pages

### 3.1 Networks

Sub-tab strip (row C, y = 74...93): two thin buttons **each half of the full window width**
(stretching, unlike rows A/B): `WinMX Peer Network` | `OpenNap Protocol Networks`; the active one is
white/sunken [obs: ref1, web/networks_wpn_tab_354b3.png].

#### 3.1.1 "WinMX Peer Network" sub-page [obs: ref1 (3.53), web/networks_wpn_tab_354b3.png (3.54)]

Content is a fixed **476-px-wide column centred horizontally** (ref1: x 275-750 in a 1024 window),
top-aligned:

```
            [        Connect         ]   [       Disconnect       ]        y 103-124 (push, 230 px each, 15 gap)
            +- Connection Status ----------------------------------+      y 142-223
            |  ███                                                  |
            |  ███   Ready                    (bold)                |
            |  ███   It is now OK to search and download.           |
            |  ▓▓▓  (black 32x56 box, lamp)                         |
            +------------------------------------------------------+
            +- Network Identity -----------------------------------+      y 242-295
            |        Screen Name:  User605         [   Change   ]  |
            +------------------------------------------------------+
            +- Connection Type ------------------------------------+      y 314-530
            | ( ) Make a secondary connection to the network        |
            |     This option is required for users connecting ...  |
            |                                                       |
            | (•) Make a primary connection to the network          |
            |     A primary connection is recommended for ...       |
            +------------------------------------------------------+
```

* Buttons: 3.53 shows `Connect` (disabled when online) and `Disconnect` [ref1]; 3.54 shows
  `Refresh` and `Disconnect` [web/networks_wpn_tab_354b3.png]. **Use `Connect` / `Disconnect`**,
  with `Connect` disabled while online and `Disconnect` disabled while offline.
* Indicator: black rectangle 32×56 at (box.x+17, box.y+17). Lamp 24×13 inset 4 px from the bottom
  and sides (green = ready, at the bottom) [measured]. Yellow lamp = middle position, red lamp = top
  position (traffic-light semantics; yellow observed in web/networks_connection_status_finding_yellow.png,
  its exact vertical position is the middle, reconstructed; red reconstructed).
* Status texts (bold headline + plain line):
  * green: `Ready` / `It is now OK to search and download.` [obs]
  * yellow: `Finding network connections` / `Please wait before doing any searching or downloading...` [obs]
  * red: `Not connected` / `Click Connect to join the network.` (reconstructed)
* Network Identity: label `Screen Name:` then the name (no field, plain text), push button
  `Change` (122×21) at the right. `Change` opens a small dialog "Change Screen Name"
  (reconstructed): edit box + `OK`/`Cancel`; the original WinMX appends `_<5-digit id>` to the name.
* Connection Type radio texts: **verbatim** (ref1):
  * `Make a secondary connection to the network`
    `This option is required for users connecting with a dial-up modem, ISDN line, or other slow
    internet connections.  Users that are on a LAN or firewalled and cannot open certain ports may
    also need to use this option.  File listings and search queries will be routed through another
    user with a primary connection to the network.`
  * `Make a primary connection to the network`
    `A primary connection is recommended for users with DSL, cable modem, T1, T3, or other types of
    high-speed internet connections.  This will provide a more stable connection and optimal
    performance, but will continuously use a small amount of bandwidth and idle CPU time to manage
    the network connection.  Users that are on a LAN or otherwise firewalled, are on broadband
    connections with very limited outgoing bandwidth, are on very congested networks, or keep WinMX
    online for short periods of time may have much better results with a secondary connection.`
  (two spaces after full stops, word-wrapped, indented under the radio label.)
* Status bar: primary `Online` · `5 Primary Connections` · `12 Incoming Secondary Connections` ·
  `4284 / 4284 SPPM` [ref1]; secondary just `Online` [web/networks_wpn_tab_354b3.png].
  Offline: `Offline` (reconstructed); connecting: `Connecting...` (reconstructed).

#### 3.1.2 "OpenNap Protocol Networks" sub-page [obs (fragments): web/networks_opennap_tab_buttons.png,
web/networks_opennap_wsx_buttons.png, web/networks_opennap_server_*.png; layout reconstructed]

```
[ Connect ][ Disconnect ][ Stop Attempts ][ Add ][ Edit ][ Remove ]   [ Find .WSX ][ Import .WSX ][ Export .WSX ]
+--------------------------------------------------------------------------------------------------+
|[+] [ServerOne]    opennap-one.example.net:8888  Ready (7842 users, 4960610 files, 190257 gigs)  | green
|[+] [ServerTwo]    napserver.example.org         Ready (6769 users, 5397155 files, 247984 gigs)  | green
|[+] [Server Number Three]  nap3.example.com:7777 Connecting...                                   | yellow
|[+] [^°^FOUR-SERVER^°^]    Four-Server.example.net:8888 Waiting... (-2:30)                       | yellow
|[+] [ServerFive]   napfive.example.com:7777                                                       | red
+--------------------------------------------------------------------------------------------------+
```

* Button labels from the help text: `Connect`, `Disconnect`, `Stop Attempts`, `Remove`; from the
  screenshot: `Find .WSX`, `Import .WSX`, `Export .WSX` (3 push buttons side by side), `Disconnect`
  (wide push button). `Add`, `Edit` from the context menu. Exact arrangement reconstructed.
* List = black tree, one row per server: `[<network name>]` + two spaces + `host:port` + two spaces +
  status; `[+]` expands to per-host-name alternates (reconstructed). No column header visible in the
  crops (reconstructed: no header).
* Status strings: `Ready (<u> users, <f> files, <g> gigs)`, `Connecting...`, `Waiting... (-m:ss)`
  (countdown to retry), `Sending <n> Files To The Server` (help text), `Logging in...`
  (reconstructed), error text in red (e.g. `Connection refused`, reconstructed).
* Context menu [obs: web/networks_opennap_server_menu.png]: `Connect` / `Disconnect` / - / `Add` /
  `Edit` / `Remove` / - / `View Server Messages` / - / `Select All`.
* `Remove` asks for confirmation (OK/Cancel). `Add`/`Edit` open a server dialog with Network name,
  Host, Port, Username, Password, "Register username with the following E-mail" checkbox (help
  text), OK/Cancel (reconstructed layout).
* `View Server Messages` opens a floating window with the server's MOTD/messages (black text view,
  colours from Appearance ▸ "OpenNap Server Msgs") (reconstructed).

### 3.2 Shared Files (3.53) / Library (3.54)

#### 3.2.1 3.53 "Shared Files", the target [obs: web/shared_files_page_353.png,
web/shared_files_page_columns_353.png, web/menu_shared_files_folder_353.png,
web/dialog_shared_file_types_353.png, web/dialog_share_folder_browse_353.png]

Row C: thin buttons with icons, same 682-px band, 5 buttons × 133 px (pitch 137/138):
`Share Folder` (green +) · `Unshare Folder` (red −) · `Refresh` (green circular arrow) ·
`Shared File Types` (page with ?) · `Scan For Media` (page with magnifier).

List (black tree), columns: `File Path` (wide) · `Size` · `Bitrate` · `Time` · `Freq`
(Size/Bitrate/Time/Freq right-aligned, ~60 px each). Root rows are the shared folders with `[+]`;
expanding shows sub-folders and files:

```
File Path                                                 Size  Bitrate   Time    Freq
[+] C:\MX Shared\
    [folder] C:\MX Shared\Artist 1\
       Artist 1 - Song.mp3                           4 388 571      128   4:34   44100
```
Folder rows have a small yellow folder icon. Context menu on a folder: **`Expand`** (bold) /
`Open Folder` / `Un-share Folder`.
* `Share Folder` → "Browse for Folder" dialog, caption text `Hold down SHIFT when clicking OK to
  EXCLUDE sub folders.`, OK/Cancel.
* `Unshare Folder` → popup menu listing the shared folders (help text).
* `Shared File Types` → dialog `Shared File Types` with check boxes: `MP3 Audio (.mp3)`,
  `OGG Audio (.ogg)`, `Video (.avi .asf .mpg .mpeg)`, `Pictures (.jpg .jpeg .gif)`,
  `Server Address Files (.wsx)`, `WinMX Color Scheme Files (.clr)`,
  `Other Audio Types (.wav .au .aiff .midi .mpc)`, `Archive (.zip .iso .rar .exe)`; label
  `Other file extensions`, edit box, `(separate with spaces)`, `OK` `Cancel`.
* `Scan For Media` → scans all drives for media and shares them (confirm first, reconstructed).
* Status bar: `<n> files shared` (reconstructed).

#### 3.2.2 3.54 "Library" (alternative, if we want the richer version) [obs: web/library_*]

Row C: five push-like thin buttons **stretched to full width**: `Add Folder` · `Remove Folder` ·
`Refresh All` · `Settings` · `Scan For Media`. Columns: `Name` (386) · `Shared` (47) · `Bytes` (105)
· `Duration` (60) · `Bitrate` (69) · `Compression` (97) · `Resolution / Freq` (97). Folder rows:
`Downloads    254 files   12 969 715 761 bytes`; filetype sub-rows `Audio (.mp3 .ogg)` with a
green ✔ / red ✖ share box; files with 16×16 type icons; incomplete files red with `0% of 30 576 575`.
Folder menu: **`Collapse`** / `Collapse All` / - / `Open In Explorer` / - / `Filetypes ▸` / -
/ `Refresh` / - / `Rebuild` / `Remove` / `Recurse Sub-Folders` / - / `Add Folder...` / - /
`Settings...` / `Refresh All`.

### 3.3 Chat

#### 3.3.1 Chat page / channel list [obs: web/chat_channel_list_354b3.png,
web/chat_channel_list_filter_host_bar.png, web/chat_list_channels_network_dropdown_354b4.png,
web/menu_channel_list_row.png, web/menu_chat_favorites.png, web/dialog_chat_warning.png]

```
[≡List Channels            ][# WinMX Peer Network  ][                 ][                 ]   row C: tab strip
[Filter][############### black edit (white text) ##############][ Join ][ Host ][ Close ]   row D
[        Join Selected Channel          ][          Refresh List          ][      Favorites      ]  row E
+-----------------------------------------------------------------------------------------------+
| Channel                                                     |  Users | Topic                    |
| A*** dads place_AD6662471A2B                                 | 6 / 108| A room for sharing AUDIO...|
| ...                                                                                             |
+-----------------------------------------------------------------------------------------------+
1959 channels                                                                          \Float/
```

* Tab-strip geometry (shared by Chat and Search row C): the 682-px band is divided into **4 equal
  slots** (~166 px wide, ~171 px pitch); unused slots are drawn as blank thin buttons [obs:
  web/chat_list_channels_network_dropdown_354b4.png shows 2 used + 2 blank slots]. With more than 3
  open tabs the slots get narrower so that all fit (the 1013-px chat shot shows ~100-px tabs),
  reconstructed rule: width = max(70, 682 / count).
* Row C is the **chat tab strip** (left-aligned): first is
  `List Channels` (icon), then one tab per open channel list/room. The channel-list tab is labelled
  with the network (`WinMX Peer Network`), room tabs with the (truncated) room name
  (`WinMxWorld.C...`) [obs: web/chat_room_window.png]. Active tab white/sunken. `List Channels`
  pops a menu of networks (`WinMX Peer Network`, then `[Net] host:port` for each connected OpenNap
  server) and opens that network's list [obs: web/chat_list_channels_network_dropdown_354b4.png].
* Row D: `Filter` (latched toggle push button, ~60 px), black edit box (fills), `Join` (disabled
  unless text), `Host` (only shown when primary + Cable or better), `Close` (closes this list tab).
  With Filter ON, the list shows only channels whose name (and topic if Settings ▸ Channels ▸
  "Include topic in channel filter") contains the text. Pasting a full room name (with hash) and
  pressing `Join` joins directly. `Host` creates a room named by the text.
* Row E: three wide push buttons, each 1/3 of the width: `Join Selected Channel`, `Refresh List`,
  `Favorites` (popup menu).
* List columns: `Channel` (315) · `Users` (85, right-aligned, `23 / 90` = users / limit) ·
  `Topic` (rest). Name format `<room name>_<12 hex digits>` (hash of host IP+port). Default sort
  none (arrival order); header click sorts.
* Double-click a row = join. Row menu: **`Join Channel`** / - / `Add To Favorites` /
  `Copy Channel Name`.
* Favorites menu: `Add Selected Channel` / - / *one item per favourite* (click = join) / - /
  `Remove ▸` (submenu of favourites).
* Status bar: `<n> channels`.
* First click on Chat per session: modal dialog **`WinMX Decentralized Chat`** with warning icon:
  ```
  *** WARNING ***

  The channels available through the WinMX Peer Network operate in a completely decentralized
  manner.  Only the user that is hosting a channel is able to moderate it.  Some channels could
  contain very offensive or graphic dialog.

  YOU SHOULD NOT CONTINUE IF YOU ARE EASILY OFFENDED OR ARE UNCOMFORTABLE PARTICIPATING IN AN
  UNMODERATED AND UNREGULATED CHAT ENVIRONMENT.

  The developers, publishers, and maintainers of the WinMX software DO NOT participate in or
  monitor these channels.  Please don't complain to us if you are upset by the actions of other
  users.

  Would you like to continue?
                         [ Continue ]  [ Cancel ]
  ```
  (centred text, verbatim from the screenshot).

#### 3.3.2 Chat room window [obs: web/chat_room_window.png, web/chat_room_header_name_topic.png,
web/menu_chat_room_commands.png, web/menu_chat_room_commands_admin_config.png]

```
[≡List Channels][# WinMxWorld.C...]                                                      row C tabs
 WinMxWorld.Com Help_49717657BABE on WinMX Peer Network          (bold, 8pt bold)          header
 Welcome to the WinMX World Help Room! << NEW ADDRESS >> please make sure to update your Favorites!
+------------------------------------------------------------+---------------------------------+
| (black output, word-wrapped, 14 px lines)                   | User            | Files | Speed |
| Welcome to the WinMXWorld.com Help Room! ...      (MOTD)    | @UserName_123...  |  1226 | DSL   |
| User836_24616 (DSL 178 files) has entered       (join)      | UserName1234 ...  |     0 | DSL   |
| <Nick> message text                                         | ...                             |
| * Nick does something                         (action)      |                                 |
|                                               [vscroll]     |                       [vscroll] |
+------------------------------------------------------------+---------------------------------+
[############ input line (black, white text) ###############]      [ Commands ][ Exit Channel ]
                                                                                    \Float/
```

* Header (face colour, 2 lines): line 1 bold `<channel name> on WinMX Peer Network`, line 2 the
  topic in normal weight. Height ≈ 45 px.
* Output: black rich-text view, word wrap, indented wrapped lines, selectable/copyable (Ctrl+C),
  backscroll limit (Commands ▸ Backscroll Limit: 100/300/500/1000 lines).
* User list: right side, ~240 px wide, black, columns `User` (136) · `Files` (60, right-aligned) ·
  `Speed` (~45, coloured per §2.4). Ops are prefixed `@`, voiced `+` (per /level_disp_*). Sorted
  alphabetically, ops first (reconstructed). Raw `#c<n>#` colour codes in names are shown verbatim in
  the list [obs].
* Bottom: input line (fills width minus buttons, 2-px sunken, colours from Appearance ▸ Input Box),
  push buttons `Commands` (73×21) and `Exit Channel` (70×21) at bottom-right.
* Line formats (colours §2.4):
  * message: `<Nick> text`, `<Nick>` in Message User Name colour (yellow), text white
    (reconstructed bracket style; matches the original WinMX default).
  * action: `* Nick text` all in Action colour (magenta) (reconstructed prefix).
  * join: `Nick (DSL 178 files) has entered`, User Join colour [obs].
  * part: `Nick has left`, User Part colour (reconstructed text).
  * topic: `Topic changed to: ...` blue (reconstructed text); MOTD lines at join in MOTD colour.
  * own messages same format as others.
  * links (`http://...`) blue underlined, clickable.
  * time stamps (Commands ▸ Time Stamps) prefix `[hh:mm]` (reconstructed formats).
* Input: Enter sends; Up/Down history (reconstructed); `/` commands (see below). Max line length 400
  (reconstructed).
* User-list context menu (reconstructed from other user menus): **`Send Message`** / - / `Browse` /
  `Whois` / - / `Add To Hotlist` / `Ignore` / - / `Copy Name`; admin entries when op
  (`Kick`, `Ban`, `Kick/Ban`, `Set Level...`).
* Double-click a user = Send Message (private message window, §5.4) (reconstructed).
* `Commands` popup [obs]:
  ```
  /action <text>
  ---------------------------------
  Admin Channel Config Commands   ▸
  Admin Level and Login Commands  ▸
  Admin Kick/Ban Commands         ▸
  ---------------------------------
  ✔ Hold Window Open After Part
  Join Channel                    (disabled while joined)
  Part Channel
  ---------------------------------
  Add To Favorite Channels
  ---------------------------------
  Clear Window
  Time Stamps                     ▸
  Backscroll Limit                ▸   (100 / 300 / 500 / 1000)
  ---------------------------------
  Help...
  ```
  Admin Channel Config Commands ▸ [obs]: `/setchannelname <channel>`, `/topic <topic>`,
  `/setmotd <motd text>`, `/motd`, `/limit <maxusers>`, `/setchannelvisible <0-1>`, -, `/kickall`,
  `/redirect <channel>`, `/allowincomingredirect <0-1>`, -, `/watchcmds [<minlevel> <maxlevel>]`,
  -, `Advanced ▸`, -, `/savecfg <1-100>`, `/loadcfg <1-1000>`. Choosing an item pastes the command
  into the input line.
  Admin Level and Login Commands ▸ (reconstructed from the command list): `/level [<user>]`,
  `/login <passphrase>`, `/setuserlevel <user> <level 5-230>`, `/setdeflevel <level 5-230>`,
  `/setvoicelevel <level 5-230>`, -, `/mklogin <access level 5-230> <passphrase>`,
  `/rmlogin <passphrase>`, `/lslogin`, `/clearlogins`.
  Admin Kick/Ban Commands ▸ (reconstructed): `/kick <user>`, `/ban <user> [minutes]`,
  `/kickban <user> [minutes]`, `/banip <user> <ip>[/nm] [minutes]`, `/unban <user>`, `/listbans`,
  `/clearbans`, `/opmsg <message>`.
* Client-side commands (verbatim from the original WinMX "channel commands" doc, June 2004):
  `/clr` (clear display), `/log [filename]` (start/stop logging to `filename.txt`),
  `/channelname` (echo the full room name, shown red in [obs: web/chat_room_channelname_output.png]),
  `/action <text>`, `/me <text>`, `/emote <text>`. Everything else is sent to the host:
  `/level`, `/login`, `/topic`, `/motd`, `/setmotd`, `/opmsg`, `/kick`, `/ban`, `/kickban`,
  `/banip`, `/unban`, `/listbans`, `/clearbans`, `/setvoicelevel`, `/setuserlevel`,
  `/setdeflevel`, `/limit`/`/setlimit`, `/kickall`/`/clearchannel`, `/watchcmds`, `/redirect`,
  `/allowincomingredirect`, `/setchannelname`, `/setchannelvisible`, `/mklogin`, `/rmlogin`,
  `/lslogin`, `/clearlogins`, all `/level_*` settings, `/setdefbanmin`, `/setssbthreshsec`,
  `/setssbmin`, `/savecfg <1-100>`, `/loadcfg <1-1000>`.
* Up to **8** rooms open simultaneously.

### 3.4 Search [obs: web/search_idle_354b4_wikipedia.png (1024 px, best layout reference),
web/search_results_322_native.gif (results), web/search_idle_annotated_354b3.png,
web/search_tabs_hash_expanded_group.png, web/search_results_nonmp3_354.png, menus]

```
[🔍✦Open New Search      ][🔍"song" ""            ][🔍"Linux" ""          ]                         row C (search tabs, 168 px each)
 Artist and / or Title
|C|[ song                                ]|              ||   Download         ||  Manually Resume...  |
|L|[                                    ]|    Search    ||Auto Find Sources - 10m||Auto Enter Queue - 100|
|E|                                       |              |
|A|
|R|
[Audio][Video][Pictures][ MP3 Audio - Any Bitrate ]|Search In New Window||Available Files On Top|| Show Full Paths |
[ All Available Networks ][    Any Connection     ]|  Stop  || Close   ||Ping On-Screen Results|| Ping All Results|
[■] Matches incomplete local file    [■] Can be added to running multi-point download    [■] Currently downloading
+---------------------------------------------------------------------------------------------------------------+
|File                                    | Bytes | Time |Bitr...| Freq | User     | Speed | Ping | Status / Server|
+---------------------------------------------------------------------------------------------------------------+
164 results                                                                                         \Float/
```

Geometry (3.54b4 at 1024 px; 3.53 identical):

| control | x range | y range |
|---|---|---|
| search tabs | 2-170, then 168-px pitch | 77-96 |
| label `Artist and / or Title` | 18 | 101-113 |
| `CLEAR` vertical button (text rotated 90°, reads bottom-to-top) | 0-16 | 114-156 |
| edit line 1 / line 2 (white, sunken) | 17-331 | 114-134 / 135-155 |
| `Search` (tall push) | 334-456 | 114-155 |
| `Download` / `Manually Resume...` | 457-579 / 580-702 | 114-134 |
| `Auto Find Sources - 10m` / `Auto Enter Queue - 100` | 457-579 / 580-702 | 135-155 |
| `Audio` `Video` `Pictures` / file-type button | 0-53, 54-107, 108-164 / 165-333 | 156-176 |
| `Search In New Window` | 334-456 | 156-176 |
| `Available Files On Top` (toggle) / `Show Full Paths` (toggle) | 457-579 / 580-702 | 156-176 |
| networks button / connection button | 0-164 / 165-333 | 177-197 |
| `Stop` / `Close` | 334-395 / 396-456 | 177-197 |
| `Ping On-Screen Results` / `Ping All Results` | 457-579 / 580-702 | 177-197 |
| legend row | 0- | 200-216 |
| results list (to status bar) | full width | 221- |

All controls form a fixed ~702-px block, left-aligned; the list stretches.

Controls & behaviour:
* Line 1 = keywords; line 2 = more keywords, `-word` excludes, `~word` must include, or
  `HASH>27fe34dc7204d10eef73d8e936d52f -7593984` for hash search (filled by "Search For
  Alternates..."). `CLEAR` empties both lines.
* `Search` starts the search **in this tab**; `Search In New Window` opens a new tab with the same
  parameters. Tab label: magnifier + `"<line1>" "<line2>"` (e.g. `"song" ""`). `Open New Search`
  creates an empty search tab. `Close` closes the tab; `Stop` stops receiving results.
* `Audio`/`Video`/`Pictures` set the file-type button to the type configured in Settings ▸ Search ▸
  File Type Buttons (defaults: Audio = `MP3 Audio - Any Bitrate`, Video = `Video (.avi .asf .mpg
  .mpeg)`, Pictures = `Pictures (.jpg .png .jpeg .gif)`).
* File-type button menu [obs: web/menu_search_filetype*.png, web/menu_search_bitrate_sub.png]:
  `MP3 Audio ▸`, `MP3/OGG Audio ▸`, `OGG Audio ▸`, `Video (.avi .asf .mpg .mpeg)`,
  `Pictures (.jpg .png .jpeg .gif)`, `Text (.txt .rtf)`, `HTML (.htm .html)`,
  `Archive (.zip .iso .rar .exe)`, `Servers (.wsx)`, `Colour Schemes (.clr)`,
  `Audio (.wav .au .aif .midi .mpc)`, `Any Non-MP3 File`, `Any File / Bitrate`.
  MP3 submenu: `Any Bitrate` / - / `Bitrate at least ▸` / `Bitrate equal to ▸` / `Bitrate at best ▸`;
  bitrate list `320 kbps`, `256 kbps`, `224 kbps`, `192 kbps`, `160 kbps`, `128 kbps`, `112 kbps`,
  `96 kbps`, `80 kbps`, `64 kbps`, `56 kbps`, `48 kbps`, `40 kbps`, `32 kbps`.
  Button text = choice, e.g. `MP3 Audio - Any Bitrate`, `MP3 Audio - At least 128 kbps`
  (reconstructed wording for the non-default), `Any Non-MP3 File`.
* Networks button menu [obs]: `All Available Networks` / - / `WinMX Peer Network` /
  `[ServerName] opennap.example.net:8889` / ... (one per connected OpenNap server).
* Connection button menu [obs]: `Any Connection` / - / `T3 or faster` / `T1 or faster` /
  `DSL or faster` / `Cable or faster` / `128K ISDN or faster` / `64K ISDN or faster` /
  `56K or faster` / `33.6K or faster` / `28.8K or faster` / `14.4K or faster`.
* `Auto Find Sources - 10m` menu [obs]: `Never`, `Every 10 min`, `Every 15 min`, `Every 20 min`,
  `Every 25 min`, `Every 30 min`, `Every 40 min`, `Every 50 min`, `Every 60 min`; label shows
  `Auto Find Sources - <n>m` or `- Never`. `Auto Enter Queue - 100` menu: `Never`, `1`...`10`, `15`,
  `20`, `25`, `30`, `35`, `40`, `45`, `50`, `60`, `70`, `80`, `90`, `100`.
  These apply to downloads started from this tab.
* `Download` = download selected rows (3.22: `Download Selected Files`); `Manually Resume...` opens
  the File Download dialog (§5.7).
* Ping buttons fill the Ping column (ms, or `?` on timeout).
* Columns, widths (px) and alignment [measured]: `File` (rest, ≥358, left) · `Bytes` (107, right) ·
  `Time` (49, right, `m:ss`/`h:mm:ss`) · `Bitrate` (43, right; header shows `Bitr...`) ·
  `Freq` (41, right, `44100`) · `User` (80, left; group rows right-aligned `2 users`) ·
  `Speed` (47, left) · `Ping` (47, right) · `Status / Server` (87+, left).
* **Grouping**: results with identical hash collapse into one parent row (default per Settings ▸
  Search ▸ Results Display):
  ```
  [+]···Artist - Song Title.mp3     4 388 571  4:34  128  44100     2 users  2 + 0   1 + 0 available users
  ```
  User = `<n> users`, Speed = `<hi> + <lo>` (hi = DSL or faster), Status = `<hi> + <lo> available
  users` or `<q1> <q2> in lowest queues`. Expanding (`[-]`) shows one child per source with its own
  user/speed/status; File/Bytes etc. repeated. Double-click on a collapsed group downloads from all
  sources (multi-point); on a child downloads from that source only. Single-source results have no
  box (indented by the box width).
* Single result row: `Artist - Song Title.mp3  5 861 376  4:53  160  44100  User233_2...  T1
  9 of 12 available`. User names are `name_12345` (truncated with `...`). With an OpenNap result,
  Status/Server shows `[ServerName] opennap.example.net:8888`.
* `Available Files On Top` sorts rows with free slots first. `Show Full Paths` shows
  `C:\Documents and Settings\...\file.mp3` in File.
* Context menu on a result [obs: web/menu_search_result.png]: **`Download`** / `Manually Download`
  / - / `Browse` / `Add To Hotlist` / `Whois` / `Send Message` / `Chat`.
* Dangerous types (exe/zip/scr...) trigger the warning dialog (§5.8).
* Status bar: `Waiting for results...` (searching, 0 results) [obs], `<n> results` [obs],
  `Search stopped - <n> results` (reconstructed).
* [iss-2] When a source had more matches than the list holds (an index tells its own total or that
  it has a next page, the last page fetched was full, or a limit of ours dropped matching results:
  `search/maxResults`, `web/maxResults` and each index's share of it, `rats/maxResults`, the pages
  asked of an index), the count reads `<n> results, more exist: add a word to see others`
  (`Search stopped - <n> results, more exist: add a word to see others` after Stop). The tool tip
  of that field names the sources, one per line, after `The list holds the first results of each
  source. These sources had more:`, e.g. `BitSearch: 1242 matches, 200 fetched`, `Knaben: more
  pages than were fetched`, `LimeTorrents: the last page fetched was full`, `Rats: the limit of 1000
  results was reached`, `All networks: the limit of 2000 results was reached`; last line `A
  narrower search (one more word) shows others. The limits are in Settings: Search, Web Search and
  Rats Search.` No notice when everything that matched arrived, for a search by hash, or while the
  results filter is in use. Search tabs are not kept between sessions, so there is no restored tab
  to carry it.

### 3.5 Hotlist [obs: web/hotlist_temporary_and_button.png, web/hotlist_temporary_offline.png,
web/hotlist_temporary_online.png, web/menu_hotlist_*.png, dialogs]

**The Hotlist is not a page but a side pane.** Clicking `Hotlist` toggles a pane docked at the
**right edge** of the main window, below row B, *next to* the current page; both the Hotlist
button and the current page button are drawn selected (white) at the same time [obs:
web/hotlist_temporary_and_button.png shows Transfers on the left and the Hotlist pane on the right,
both buttons white; help text: "This will open on the side for you"]. Clicking `Hotlist` again
hides the pane. Pane width ≈ 190-260 px (reconstructed default 200, resizable with a splitter).

```
 ...current page...                    | [      Hotlist Options      ]  |   push button, full pane width, 19 px
                                       | +---------------------------+ |
                                       | |-------- Temporary --------| |   #FF8080 rule + centred label
                                       | | User876_62643 WinMX       | |   #FFFFCC (white in 3.54b3 shot)
                                       | | User810003_61603 WinMX    | |
                                       | |---------- Online ---------| |
                                       | | UserName [NetName] opennap.example.net:8888          |  #00FF00
                                       | |--------- Offline ---------| |
                                       | | UserName2 [NetName] opennap2.example.net:1111        |  #FF4040
                                       | +---------------------------+ |
```
Sections are only drawn when non-empty (Online/Offline only with permanent OpenNap contacts).
* Entry format: `<user> <network>` for WinMX (`User876_62643 WinMX`),
  `<user> [<net>] <host:port>` for OpenNap. Templates configurable (Hotlist Options).
* Sections: `Temporary` (WinMX 3.53 users you messaged/added this session; lost on exit), `Online` /
  `Offline` (permanent OpenNap contacts).
* `Hotlist Options` menu [obs]: `Add User...` / - / `Auto Responder ▸` (`Add/Remove...` + list of
  responders, checked = active) / - / `Privacy Level...` / - / `Confirm Remove` (check) /
  `Browse on Double-Click` (check) / - / `Change Temp User Display Template...` /
  `Change Offline User Display Template...` / `Change Online User Display Template...`.
* User menu [obs]: **`Send Message`** / `Chat` / - / `Perm add to list` / - / `Browse` / `Whois` /
  - / `Ignore` / - / `Rename on list` / - / `Remove`.
* Double-click = Send Message (or Browse if "Browse on Double-Click").
* Auto Responders dialog [obs]: title `Auto Responders`, buttons `Insert New` / `Remove Selected`,
  list of names (top), multi-line text of the selected responder (bottom). `Insert New` →
  `New Auto Responder`: `Enter a title for your new auto-responder`, edit, `OK` / `Cancel`.

### 3.6 Transfers [obs: web/transfers_page_354b3.png (layout), web/transfers_downloads_header_354b4.png,
web/transfers_uploads_header_354b4.png, menus, help pages]

```
[Add Torrent...][Add Link...] [Clear Complete][Load Incomplete][Purge Users][Queuing...][Options...][  Open Incoming Files Folder  ]   row C (centred)
     [Cancel][Clear][Retry][ Find Sources Now ][Auto Find Sources - 10m][Auto Enter Queue - 100]            row D (centred)
+-----------------------------------------------------------------------------------------------------------+
|File                               | User  -  AFS  -  AEQ | Speed |  Bytes            | Status       | K/s | Time Left |
|[-] Artist - Song Title (Long Name) 192.mp3   | 10m - 100 |       | 0 of 5,792,882    | Finding sources... |  |   |
|      +-- User233_21212          ...                                 Waiting for Network Reply...               |
+-----------------------------------------------------------------------------------------------------------+
 0 downloads from 0 users at 0 bytes per second total                                               (status line, face)
=========================================== splitter =========================================================
          [Clear Complete][Clear Incomplete][     Cancel     ][      Clear      ][Queuing...][Options...]   row (centred)
+-----------------------------------------------------------------------------------------------------------+
|File                       | User           | Speed  | Bytes                | Status             | K/s  | Time Left|
|Artist - Song.mp3          | user_21212     | Unknown| 0 of 5,576,633       | Timed out (Waiting for incoming conn...| |
|Song 2.mp3                 | user_55555     | Unknown| 3,416,968 of 6,8...  | [███49%   ]        | 6.51 | 8:55     |
+-----------------------------------------------------------------------------------------------------------+
 0 uploads to 0 users at 0 bytes per second total   (reconstructed)                                    \Float/
```

* Button rows are **centred** groups of classic push buttons, 19 px high, 3 px apart vertically,
  gaps 0-7 px. Widths at 690 px window [measured]: row C 96, 93, 93, 60, 60, 169; row D 60, 60, 60,
  121, 135, 135. Upload row: 96, 96, 130, 130, 60, 60.
* **Add Torrent... / Add Link...** [iss-10] (#36): row C starts with two joined buttons `Add Torrent...` (81)
  and `Add Link...` (66), then a 6-px gap and the classic row. They run the very actions of the list's menu
  entries `Open Torrent File...` (the .torrent chooser, title `Open Torrent File`) and `Paste Link...` (the
  Add Link dialog, filled with a link on the clipboard); every menu of the download list has those two entries
  and `Open Torrent File To ▸`: the empty area (first), a file row and a source row (last, after a separator).
* **Rows that do not fit** [iss-10] (#36): a row keeps the classic widths while they fit (3 px left on each
  side); otherwise every button shrinks towards the width its text needs (the menu buttons: their longest
  text), and when even that does not fit the row breaks into more lines, 22 px apart, between groups where it
  can; the next row and the list move down. No text is cut at the smallest window (400 px at 100 %, 682
  design px above), also with the Hotlist beside the page: at 400 px row C and row D take two lines each.
* Labels verbatim (3.53 = 3.54): row C `Clear Complete`, `Load Incomplete` (becomes
  `Clear Incomplete` when there are incompletes with AFS = Never and AEQ = Never), `Purge Users`,
  `Queuing...`, `Options...`, `Open Incoming Files Folder`; row D `Cancel`, `Clear`, `Retry`
  (enabled when a user row is selected), `Find Sources Now`, `Auto Find Sources - <n>m`,
  `Auto Enter Queue - <n>` (per selected file; same menus as Search). Upload row: `Clear Complete`,
  `Clear Incomplete`, `Cancel`, `Clear`, `Queuing...`, `Options...`.
  `Queuing...` opens Settings at File Transfers ▸ Queuing; `Options...` at File Transfers.
* Download list columns [measured at 1025 px]: `File` (~430) · `User  -  AFS  -  AEQ` (~200) ·
  `Speed` (~48) · `Bytes` (~130, right) · `Status` (~85) · `K/s` (~50, right) · `Time Left`
  (~75, right). File rows are tree parents; each source user is a child row, folded away by default
  (new downloads and the downloads restored at start alike); Settings ▸ File Transfers ▸ "New
  downloads expanded by default" (off by default, owner's request) opens them all.
  * File row: name; User col `<afs>m - <aeq>` e.g. `10m - 100` (or `1 user - 15m - 10` when
    collapsed, [obs: web/transfers_download_row_progress.png]); Bytes `0 of 5,792,882` /
    `12,240 of 31,840`; Status = aggregate (`Finding sources...` yellow, progress bar while
    transferring, `Complete`); K/s `0.00`; Time Left `0:44`/`1:02:10`.
  * User row: user name, Speed connection class, Bytes for that source, Status = per-source status
    string (§2.3, e.g. `Remotely Queued 7`, `Busy (4 Users in Queue)`, `Timed Out (Waiting for
    Network Reply)`).
  * Inactive (no-source/failed) file rows red [obs].
* Status line under downloads: `<n> downloads from <u> users at <b> bytes per second total` [obs].
* **Filter** [iss-5] (#30): one `Filter:` field with a `Clear` button at the right end of the status line
  under the downloads (the two button rows do not move; at 1024 px the field takes at most half the line).
  It filters both lists with the search page's rules (words, `-word` leaves out, `"a phrase"`), on the
  name, user, network (Speed column) and status. While it hides rows the status line starts `<x> of <y>
  downloads shown; ` and the uploads' status field `<x> of <y> uploads shown; `. `Esc` in the field and
  `Clear` empty it, `Ctrl+F` in Transfers puts the cursor in it, the text is not kept over a restart (no
  setting). The buttons and menu entries that act on the selected rows act only on the rows shown (Select
  All selects the shown rows, a hidden row is never acted on); the buttons and entries for all rows
  (`Clear Complete`, `Clear Incomplete`, `Purge Users`, `Pause All`, `Resume All`) still act on every row,
  hidden or not, and their tool tips say so.
* **Network column** [iss-10] (#41; `Speed` only while Settings shows exact sizes) of a file row is never
  empty and names only what is true now, as `BT+eD2k`: a download, the networks its sources are on (or were
  found on when none is usable any more), `None yet` before any is found; a finished download, the networks
  that offer the file now: BitTorrent while its torrent seeds (or while the library seeds the file as a
  torrent, `bt/seedLibrary`), every other network that serves files while it is on and connected and has the
  file from Shared Files (eD2k and Kad only with its eD2k hash; OctoMX not while it is only there over I2P),
  `Not shared` when none does. A torrent over I2P names it: `BT+I2P` (also over I2P, while I2P is ready), `I2P`
  (only over I2P). The tool tip spells it out (`Offered now on: BitTorrent, eD2k`, `Sources found on: ...`).
  `None yet` and `Not shared` sort after the networks both ways; the filter finds them. An upload row names
  the peer's network, else the upload's own (a seed of the library: `BT`), else its line, else `Unknown`.
* Upload list columns [measured]: `File` (~230) · `User` (~90) · `Speed` (~46) · `Bytes` (~104,
  `583,408 of 6,110,...`) · `Status` (~80, progress bar or text) · `K/s` (~50) · `Time Left` (~65).
* Download file-row menu [obs: web/menu_transfers_download_file*.png]:
  `Cancel` / `Clear` / - / `Delete File` / `Trim 10K from end of file` / - / `Find Sources Now` /
  `Auto Find Sources - N ▸` / `Auto Enter Queue - N ▸` / - / `Search For Alternates...` /
  `Search For Similar...` / - / `Open` / `Play` (or `Start` for executables). For a completed .wsx:
  `Clear` / - / `Delete File` / - / `Search For Alternates...` / `Search For Similar...` / - /
  `Import`.
* Download user-row menu [obs: web/menu_transfers_user_row.png + help]: `Cancel` / `Clear` / - /
  `Bandwidth Priority ▸` (disabled unless outgoing throttle) / - / `Browse` / `Send Message` /
  `Whois` / `Add To Hotlist` / - / `Open` / `Play` / `Enqueue`; plus `Retry`,
  `Enter Remote Queue`, `Start Transfer` when applicable (help text).
* Upload menu [obs]: `Start Transfer` / `Cancel` / `Clear` / - / `Bandwidth Priority ▸` / - /
  `Browse` / `Send Message` / `Whois` / `Add To Hotlist` / - / `Open` / `Play` (+ `Enqueue`).
  Bandwidth Priority submenu [obs]: `x10`, `x8`, `x6`, `x5`, `x4`, `x3`, `x2`, `x1.5`, `● Normal`,
  `90%`, `80%`, `70%`, `60%`, `50%`, `40%`, `30%`, `20%`, `10%`.
* `Delete File` → `Confirm File Delete`: `Are you sure you want to send '__INCOMPLETE___<name>...' to
  the Recycle Bin?` `Yes` / `No` [obs]. Incomplete files on disk are named `__INCOMPLETE___<name>`.
* Double-click a completed download = open it; on an upload = nothing (reconstructed).
* Starting a download switches to Transfers if Settings ▸ File Transfers ▸ "Switch to Transfers
  window when starting downloads".

### 3.7 Bandwidth [obs: web/bandwidth_graph_page.png]

* Page = two stacked graphs filling the whole page area, separated by a 3-px face-colour gap:
  **incoming on top, outgoing at the bottom**. No buttons.
* Each graph: black background, horizontal grid lines `#808080` every round step (2000 / 5000 B/s),
  white labels at the left (y-axis in **bytes per second**, plain integers `18000`, `16000` ...),
  plot area starts ~48 px from the left; newest sample at the right, scrolls left; **stacked filled
  areas** per category (bottom → top: WPN Incoming Sec / WPN Outgoing Sec, WPN Packets, WPN Primary,
  OpenNap, Downloads/Uploads, Other, order reconstructed from the picture: blue at the bottom,
  magenta, orange, then yellow uploads on top in the outgoing graph). Auto-scaling y.
* Sample = rolling average over Settings ▸ Bandwidth Throttle ▸ "BW Graph Rolling Avg. Duration"
  (default `2 seconds`/`4 seconds`).
* Status bar: `Incoming (top) 8,953 bytes per second   Outgoing (bottom) 7,651 bytes per second`.

---------------------------------------------------------------------------------------------------

## 4. Status-bar strings (summary)

| page | text | source |
|---|---|---|
| Networks (primary) | `Online` · `5 Primary Connections` · `12 Incoming Secondary Connections` · `4284 / 4284 SPPM` | ref1 |
| Networks (secondary) | `Online` | web/networks_wpn_tab_354b3.png |
| Shared Files | `<n> files shared` | reconstructed |
| Chat list | `1959 channels` | web/chat_channel_list_354b3.png |
| Chat room | (empty) | web/chat_room_window.png |
| Search | `Waiting for results...` / `164 results` | web/search_idle_354b4_wikipedia.png, ref2 |
| Transfers | inline status lines (`0 downloads from 0 users at 0 bytes per second total`) | web/transfers_page_354b3.png |
| Bandwidth | `Incoming (top) 8,953 bytes per second   Outgoing (bottom) 7,651 bytes per second` | web/bandwidth_graph_page.png |
| Browse | `Finished downloading list> 2320 files (665,937 megs) total` | web/browse_window_354b4.png |
| Ignored Users | `6 users in list` | web/ignored_users_window.png |

Every page/window status bar ends with the Float tab + size grip.

## 5. Secondary windows and dialogs

### 5.1 Ignored Users [obs: web/ignored_users_window.png, web/ignored_users_window_empty_354b3.png]

Tool window (small caption, red ignore icon, title `Ignored Users`), ~350 × 250, resizable (size
grip). Top: three equal thin push buttons `Add` · `Whois` · `Remove` (Whois/Remove disabled with no
selection). Black list (no header), entries `#FFFFCC`:
`UserName [NetName] opennap.example.net:1111`, `WinMXWorld.bot123_42591 WinMX 904174ce1871`
(name, network, hash). Bottom status `<n> users in list`. Holds up to 512 entries (FIFO). Multi-
select with Shift/Ctrl. `Add` (OpenNap only) asks name + network.

### 5.2 Browse window [obs: web/browse_window_354b4.png, web/browse_window_and_transfers.png]

Floating window (binoculars icon), title `<user> on WinMX` (+ connection info), default ~640 × 930.
```
[ Refresh ][ Send Message ][ Whois ][ Add To Hotlist ][ Show Full Paths ]
[ Download ][ Manually Resume... ][Auto Find Sources - 15m][Auto Enter Queue - 10]
[■] Matches incomplete local file [■] Can be added to running multi-point download [■] Currently downloading
+ File | Bytes | Time | Bitrate | Freq (reconstructed beyond Bytes) ------------------------------+
| (black list; folders as tree when not "Show Full Paths")                                        |
+-------------------------------------------------------------------------------------------------+
Finished downloading list> 2320 files (665,937 megs) total
```
Status while loading: `Downloading list...` (reconstructed). Same row colours/menus as Search.

### 5.3 Whois (reconstructed)

Small modeless window titled `Whois: <user>`; read-only text (black bg, white text) such as:
```
User:        User605_12345
Connection:  DSL
Files:       1234 (12,345 megs)
Uploads:     2 of 3 available, 0 in queue
Online:      2 hours 13 minutes
Client:      WinMX v3.53
```
buttons `Browse`, `Send Message`, `Close`. (Whois data in the original WinMX = number of files, connection type,
online time, queue/slots, per help text.)

### 5.4 Private message window (reconstructed)

Floating window per user, title `<user> - Private Message`, ~420 × 300. Same widgets/colours as a
chat room minus the user list (Appearance ▸ "Private Chat Window" colours): black output, input line
at the bottom, buttons at bottom-right `Browse` · `Whois` · `Add To Hotlist`, Float tab. Incoming PM
from a new user opens the window (unless privacy settings block it), adds the user to Hotlist ▸
Temporary, plays the message alert (Settings ▸ Incoming Msgs). Auto-responder text is sent
automatically when enabled.

### 5.5 Close prompt [obs: web/dialog_close_prompt_minimize_or_exit.png]

Title `WinMX`. Text `Would you like WinMX to exit or would you like it to continue running in the
background?` Radios `Minimize to the tray and run in background` (default) / `Completely exit the
program`; (when downloads run, extra radio `Exit when downloads have finished`, help text);
text `You can always exit the program completely by right clicking the tray icon or clicking the
icon in the upper left corner of the main WinMX window.`; check box `Don't show this again`; `OK`.
**§8.11:** radios `Exit OctoMX` (default, first) / `Keep running in the tray`, check box
`Do not ask again`.

### 5.6 Chat warning, see §3.3.1.

### 5.7 File Download / manual resume [obs: web/dialog_file_download_manual_resume.png]

Title `File Download`. `The file you are about to download:` / indented file name /
`from <user> on WinMX` / `may be resumed from partially downloaded file(s) on your computer.` /
`What would you like to do?` radios `Save to a new file`, `Manually browse for the file to resume
from`, `Resume from the partially downloaded file:` (default) / list of candidates
(`<name>   Compatible multi-point download`, `<name>   Incomplete file (0 bytes)`) /
`If the file you choose to resume from is being used by another single point transfer, that transfer
will be cancelled before this download starts.` / `OK` `Cancel`.

### 5.8 Dangerous file warning [obs: web/dialog_dangerous_file_warning.png]

Title `WinMX`, warning icon: `The file you are about to download` / file name / `may be executable
and could potentially contain a virus or other code that could be very harmful to your computer.
It is strongly recommended that you do not download this file.` / `Download this file anyway?` /
`(You can disable this type of warning for this session in the program settings.)` / `Yes` `No`.

### 5.9 Setup Wizard (reconstructed, no screenshot found)

Modal wizard (Back/Next/Cancel), launched on first start and by Settings ▸ `Setup Wizard...`
(which first asks `Clear All Current Settings Before Running Setup Wizard?` Yes/No/Cancel, help
text). Pages: (1) Welcome; (2) Screen name; (3) Connection type (same radio list as Settings ▸
Internet Connection); (4) Incoming TCP port test (`Testing TCP port 6699...` → success/failure,
fallback "Unable to accept incoming TCP connections"); (5) UDP port test (6257) likewise;
(6) Incoming files folder + shared folders; (7) Finish (`Connect to the network now`).
[lang-1] The Welcome page has `Language:` with the same list as Settings ▸ Appearance above `Interface
size:`, preselected from misc/language (default: the system's language). On the first start a new choice
shows the wizard again at once in that language, with everything entered so far kept; from Settings the
restart question follows Finish. While a language file is in force the wizard is not rebuilt and a note
under the list says `The language file <name> is in use: its texts show instead. Settings, Appearance can
remove it.` (tool tip: the file's path).

---------------------------------------------------------------------------------------------------

## 6. System menu, tray, minimise, sounds

### 6.1 System menu (window icon) [obs: web/menu_system_and_tray.png left]
`Hide` (highlighted/first) / `Exit` / - / `Exit When Transfers Finish` /
`Shutdown When Transfers Finish` / - / `Auto - Startup` / - / `Reset All Windows` / - / standard
`Restore`, `Move`, `Size`, `Minimize`, `Maximize`, -, `Close  Alt+F4`.

### 6.2 Tray icon menu [obs: same file, right]
`Show` / **`Hide`** (bold default) / - / `Exit When Xfers Stop` / `Shutdown When Xfers Stop` / - /
`Reset All Windows` / - / `Auto - Startup` / - / `Exit`. Double-click the tray icon = Show/Hide.
Tooltip = window title text (reconstructed). §8.11: `Color Theme ▸` after `Reset All Windows` ([theme-1] now `Theme ▸`).

### 6.3 Close behaviour
Settings ▸ Miscellaneous "When main window closed:" `Prompt` (default) / `Minimize to tray` / `Exit`.
§8.11: `Keep running in tray` instead of `Minimize to tray`; the minimise button never goes to
the tray; without a system tray the close button exits.

### 6.4 Sounds
Only the incoming-message alert (Settings ▸ Incoming Msgs & Privacy: `Quiet` / `Use System Beep` /
`Browse for .wav file...`). No other sounds documented.

---------------------------------------------------------------------------------------------------

## 7. Settings dialog

Modeless dialog, title `Settings` (tools icon), fixed size **533 × 376** (outer) [obs: all
settings shots]. Left column (x 12-205): push button `Setup Wizard...` (y 30-52), tree view (white,
classic, dotted lines, `[+]/[-]`, y 62-327), push button `Close` (y 337-360). Right area x 215-525 =
page (no frame). Selecting a tree item shows its page; selected item highlighted (gray when the tree
lacks focus).

Tree (3.53/3.54) [obs: web/settings_*]:
```
[+] Appearance
     OpenNap Network Window | OpenNap Server Msgs | Library Window | Channel List Window |
     Channel Window | Search Window | Hotlist | Browse Window | Private Chat Window |
     Ignored Users Window | Transfers Window | Bandwidth Window
     (first items above "OpenNap Network Window" scrolled out of view, reconstructed:
      "Main Window", "WinMX Network Window")
[-] Internet Connection
     Outgoing TCP Connections
     Incoming TCP Connections
     In/Out UDP Packets
     Host Name Resolution
    WinMX Peer Network
    OpenNap Networks
    Incoming Msgs & Privacy
    Library
    Channels
    Search
[-] File Transfers
     Queuing
    Bandwidth Throttle
    File Launching
    Miscellaneous
```
[set-2] Not in the original: a search field (`settingsFind`, hint `Search settings`) in the last rows of
the tree (client 9,287 194 x 20; the tree ends at y 283). While it has text, only the pages with matching
settings stay in the tree, all open, and the matching settings of the open page get a yellow ground and a
frame. Enter goes to the next match (dark blue frame) and its page, Tab from the field into that setting,
Esc clears, Ctrl+F goes to the field. Found are captions, group titles, tool tips, choices, schema labels
and a list of other words (`settings_search.cpp`), in any case and word order. Empty field: the window
as before.

(3.31 used `Colors` instead of `Appearance` and lacked Library/Channels [obs: ref4]. "Advanced
Settings" appears only with the community patch, omit.)

### 7.1 Appearance [obs: web/settings_appearance_page.png]
Column of push buttons (x 229-512, 23 px high, 5-px gaps):
`Load Standard Dark Background / Light Text Defaults`, `Load Standard Light Background / Dark Text
Defaults`, `Load Color Scheme From File...`, `Save Current Color Scheme To File...`,
`Search For Color Scheme Files` (double height), `Change Normal Font...`, `Change Dynamic Font...`,
`Change Large Font...`, `Load Language From File...`, `Reset Language To English`; text
`For more information about language files,visit:` and link `http://www.winmx.com/lng/`.
[lang-1] Deviation: the row of `Reset Language To English` holds `Language:` and a drop-down list
(misc/language): `System language (<name>)`, `English`, then each shipped language under its own name
(`Italiano`), and `From file: <name>.qm` while a file is loaded (§ Language file below).

Sub-pages = a grid of **colour buttons**: each is a push button with the element name at the left
and a 30×9 colour swatch (1-px black border) at the right; click → standard Windows colour picker.
* Channel Window [obs]: full-width `Channel Background`; half-width pair `Message Text` |
  `Message User Name`; full-width `Action/Emote Text`, `User Join Text`, `User Part Text`,
  `Channel MOTD`, `Topic Change`, `Server Error`; caption `USER LIST`; `OpenNap Traffic`, `Other`,
  `Background`; quarter-width `Unk`, `14.4`, `28.8`, `33.6`, `56K`, `64K`, `128K`, `Cable`; third-
  width `DSL`, `T1`, `T3+`; caption `INPUT BOX`; half-width `Background` | `Text`. Defaults §2.4.
* Bandwidth Window [obs]: two columns `Incoming Graph` / `Outgoing Graph`, each with `Background`,
  `Labels`, `Lines`, `Uploads`, `Downloads`, `WPN Primary`, `WPN Packets`, `WPN Incoming Sec`,
  `WPN Outgoing Sec`, `OpenNap Traffic`, `Other`. Defaults §2.5.
* Other windows (reconstructed, same pattern): `Background`, `Text`, `Selection`, the
  connection-class colours (`Unk` ... `T3+`), bitrate colours, and per-window extras (Search: the 3
  legend colours, `Partial File`; Transfers: one colour per status family; Channel List: `Channel`,
  `Users`, `Topic`; Hotlist: `Section Headers`, `Temporary`, `Online`, `Offline`).

### 7.2 Internet Connection [obs: web/settings_internet_connection.png]
Group `Connection Type`, radios in two columns: `Unknown`, `14.4K dial-up`, `28.8K dial-up`,
`33.6K dial-up`, `56K dial-up`, `64K ISDN or satellite` | `128K ISDN`, `Cable`, `DSL`, `T1`,
`T3 or faster`. Buttons: `Outgoing TCP Connection Settings...`, `Incoming TCP Connection
Settings...`, `Incoming and Outgoing UDP Packet Settings...`, `Host Name Resolution / DNS
Settings...` (jump to the sub-pages). Text `You may need to restart WinMX for any of these settings
to take effect.`

#### Outgoing TCP Connections [obs]
`Connection attempts timeout after [25] seconds`; group `Proxy Server`: radios
`Don't use a proxy server (connect directly)` / `Use SOCKS4 proxy` / `Use SOCKS5 proxy`; disabled
fields `Address  (if port not 1080, use ip:port format)`, `Proxy Login Name (if required by proxy
server)`, `Password (if required by proxy server)`, check `Push host names through SOCKS5 proxy`.

#### Incoming TCP Connections [obs]
Header `YOU NEED TO RESTART WINMX FOR THESE SETTINGS TO TAKE EFFECT.` (centred). Radio
`Listen on port [6699] for incoming TCP connections` + `Important:  If you are behind a software or
hardware firewall, home cable/dsl router, internet connection sharing, OR access the internet through
a LAN, you may need to map an incoming TCP port through your router, firewall, or ICS software to
your local computer to use this option.  If you are having difficulty doing this, you should use the
other option.`; radio `Unable to accept incoming TCP connections` + `Use this setting if you are on
a LAN or behind a firewall, router, or internet connection sharing and are unable to accept incoming
TCP connections and can't do anything about it.`

#### In/Out UDP Packets [obs]
Same header. Radio `Send and receive UDP datagrams on port [6257]` + `Important:  If you are behind
a software or hardware firewall, home cable/dsl router, internet connection sharing, OR access the
internet through a LAN, you may need to map a UDP port through your router, firewall, or ICS software
to your local computer to use this option.  If you are having difficulty doing this, you should use
the other option.`; radio `Unable to send or receive UDP datagrams on any port` + `Use this setting
if you are on a LAN or behind a firewall, router, or internet connection sharing and are unable to
send and receive incoming UDP packets and can't do anything about it.`

#### Host Name Resolution [obs]
`DNS queries time out after [30] seconds`; group `Host Name Lookup`: radio `Use operating system to
resolve host names` + `Most users should use this option.`; radio `Use external DNS server to
resolve host names` + fields `Address` / `Port [53]`; `Note:  Pushing host names directly through a
SOCKS5 proxy server overrides these settings.`

### 7.3 WinMX Peer Network [obs: web/settings_winmx_peer_network.png]
Toggle push button `Automatically connect on startup` (full width, latched). Group `Preferred Peer
Cache`: radios `North America`, `Europe`, `Australia and NZ`, `South America`, `Asia`, `Africa`.
Group `Primary Connection Advanced Settings`: `These settings should only be changed by expert
users.`; `Allocated Bandwidth [7 KB/s OUT  10.5 KB/s IN ▼]`; bold-caps note `THIS DOES NOT INCLUDE
BANDWIDTH FOR DOWNLOADS/UPLOADS OR OPENNAP TRAFFIC.` followed by `If you need to allocated less
bandwidth for the network connection, you should use a SECONDARY connection instead.  Allowing more
bandwidth for your primary connection may result in slightly better results, but you should make
sure you don't allocate so much that your uploads and downloads are slowed.`;
`Search Thread Priority [IDLE (Recommended) ▼]`; `Search Thread Duty Cycle [50% ▼]`;
check `Allow primary connection with CPU under 266MHz`. Bottom full-width `Reset Defaults`.

### 7.4 OpenNap Networks [obs]
`Default Login [Me_Here]`, `Default Password (leave blank for random) [   ]`, button
`Reset all server login params to default`, `Login attempts timeout after [121] seconds`,
`Limit simultanious connection attempts to [10]` (sic), check `Do not import raw IP addresses from
WSX files` (checked).

### 7.5 Incoming Msgs & Privacy [obs]
Group `Incoming Message Privacy`: radios `Allow incoming messages from any source` /
`Only allow messages from the following sources :` with checks (enabled only for 2nd radio)
`Users on your hotlist (both perm and temp)`, `Users you are downloading from`, `Users you are
uploading to`, `Users in the same chat room`. Group `Incoming Message Alert`: current value text
(`Nothing`), buttons `Quiet`, `Use System Beep`, `Browse for .wav file...`.

### 7.6 Library [obs]
Group `Available Filetypes`: list with header `Name`: `Audio (.mp3 .ogg)`, `Video (.asf .avi .mpg
.mpeg)`, `Pictures (.png .jpg .jpeg .gif)`, `Text (.txt .rtf .pdf)`, `HTML (.htm .html)`,
`Archive (.zip .iso .rar .r##)`, `Executable (.exe)`, `Other Audio (.mpc .au .aif .wav .midi)`,
(`Servers (.wsx)`, `Colour Schemes (.clr)` below the fold); buttons `New`, `Edit`, `Move Up`,
`Add Defaults`, `Remove`, `Move Down`.

### 7.7 Channels [obs]
Checks `Fetch channels immediately when list opened` (on), `Include topic in channel filter`,
`Allow channel output backscroll over 1000 lines.` + `This is NOT RECOMMENDED because word-wrap
recalculating becomes very time consuming when channel windows with very large backscroll buffers
are re-sized.`

### 7.8 Search [obs]
Group `Default Search Parameters`: buttons `MP3 Audio - Any Bitrate`, `Any Connection`. Group
`Default Download Parameters`: `Auto Find Sources - 10m`, `Auto Enter Queue - 100` (install defaults
were "Remember previous setting"/15 and 10). Group `File Type Buttons`: three rows edit + button:
`Audio` / `MP3 Audio - Any Bitrate`, `Video` / `Video (.avi .asf .mpg .mpeg)`, `Pictures` /
`Pictures (.jpg .png .jpeg .gif)`. Group `Results Display`: radios `Groups of duplicate results
collapsed by default` / `Groups of duplicate results expanded by default`.

### 7.9 File Transfers [obs: web/settings_file_transfers.png]
Group `Incoming Files Folder` with path text and `Change...`. Rows (check + label + spin + `seconds`):
`Purge inactive DL sources after [60]` (✔), `Clear incomplete downloads after [600]`,
`Clear complete downloads after [300]`, `Clear incomplete uploads after [300]`,
`Clear complete uploads after [300]`; no-check rows `Pending downloads timeout after [300]`,
`Running downloads timeout after [300]`, `Pending uploads timeout after [300]`,
`Running uploads timeout after [300]` (install default 45). Checks `Switch to Transfers window when
starting downloads`, `New downloads expanded by default`, `Suppress dangerous filetype warning (this
session only)`, `Suppress dangerous filetype warning (permanent)`. Full-width `Reset Defaults`.

#### Queuing [obs]
`Max total downloads [40]`, `Max downloads per user [12]`, `Max total uploads [3]`, `Max uploads per
user [4]` (spin boxes, right-aligned labels); check `When there are [2] or more uploads, change` /
`OpenNap reported connection speed to [14.4 ▼]`.

### 7.10 Bandwidth Throttle [obs]
`☐ Limit incoming bandwidth [15000] bytes per second`, `☑ Limit outgoing bandwidth [24000] bytes per
second`; text `Includes bandwidth used by all file transfers, WinMX Peer Network traffic and OpenNap
traffic.` / `If you have a broadband connection you should set outgoing bandwidth to about 85% of
total capacity for optimal` / `If you are using an ADSL connection that has very limited outgoing
bandwidth (128 kbps), you may have better results with a SECONDARY WinMX Peer Network connection.` /
`If you have a PRIMARY CONNECTION to the WinMX Peer Network, you can adjust the amount of bandwidth
allocated specifically for that connection by changing the value in the "WinMX Peer Network"
settings.`; separator; `Throttle Process Interval [200 ms ▼]` + `This setting alters the
'resolution' of the bandwidth throttle.  Please only change this setting if you're an EXPERT user.`;
separator; `BW Graph Rolling Avg. Duration [4 seconds ▼]`.

### 7.11 File Launching [obs]
`These settings affect the launching options in the context menus in the Transfers and Library
windows. (Leave these settings alone if you aren't sure what you're doing.)`; `Title (displayed on
menus)` combo + `Save` `Delete`; `( %path% will be replaced with the actual file path )`; fields
`File Ext`, `Action`, `Command`, `Params`, `Working Dir`; `DON'T FORGET TO PRESS SAVE IF YOU'VE
CREATED A NEW ENTRY`. Default entries: Open, Play, Enqueue, View (help text).

### 7.12 Miscellaneous [obs]
Group-less frame `When main window closed:` radios `Prompt` / `Minimize to tray` / `Exit`; toggle
push button `Start WinMX hidden in system tray automatically when computer starts` (2 lines);
separator; `WinMX Main Thread Priority [Normal (Recommended) ▼]` + `(Be VERY careful if you are
going to adjust this setting.)`

---------------------------------------------------------------------------------------------------

## 8. Adaptation notes (OctoMX: BitTorrent + eD2k/Kad + Gnutella + HTTP + own overlay)

Principle: keep every widget, position, colour and almost every label; change only words that would
be false. Where the backend has no equivalent, keep the control and give it the nearest meaning
rather than removing it. Proposed relabellings (old → new):

### 8.1 Global
* Title: `WinMX v3.53  <Online P=5 S=12 spm=4284>` → `OctoMX v<ver>  <Online P=<p> S=<s>
  spm=<n>>` where P = overlay peers we route for / connected "primary" links (incl. DHT routing
  table "good" nodes is too big, use overlay links + eD2k server + Gnutella ultrapeers count),
  S = incoming connections accepted, spm = search requests per minute we answered/forwarded
  ([res-1] answered with our shared files; a Soulseek search seen but not answered does not count).
  Secondary mode: `<Online h:mm:ss>`. Uploads suffix unchanged. OpenNap suffix becomes
  `<Networks: 4 nets online, 1 pending 1234567 users ...>` (users/files where known).
* News bar: our own status/news line ("Ready, 4 networks online"), same yellow-on-black.
* Page buttons: `Networks`, `Shared Files`, `Chat`, `Search`, `Hotlist`, `Transfers`,
  `Bandwidth`, `Ignored`, `Settings`, `Help`. [owner's choice, see §8.11: the row is ordered
  `Networks`, `Shared Files`, `Search`, `Transfers`, `Bandwidth`, `Chat`, `Hotlist`.]

### 8.2 Networks
* Sub-tab 1 `WinMX Peer Network` → **`OctoMX Peer Network`** (the classic label with our
  name): same page = overall status. Lamp: green when at least one network can search and
  download (`Ready` / `It is now OK to search and download.`), yellow while bootstrapping
  (`Finding network connections`), red when nothing connects.
* Connection Type: keep both radios and texts nearly verbatim; meaning: *primary* = accept incoming
  connections, run as overlay router / DHT full node / Gnutella ultrapeer-capable / eD2k High-ID;
  *secondary* = leaf/client-only (NAT, Low-ID). Replace "File listings and search queries will be
  routed through another user with a primary connection", still true for our overlay; keep.
* Status bar: `Online  5 Primary Connections  12 Incoming Secondary Connections  4284 / 4284 SPPM`
  → same fields with our counts. [fw-ui] The third field is `12 Transfer Peers`: it counts the download sources
  in contact (connected or waiting in their queue) and the uploads (NetworkSummary::secondary), most of them
  connections OctoMX opened, never only incoming ones; its tool tip says so.
* Sub-tab 2 `OpenNap Protocol Networks` → **`Other Protocol Networks`**. Same black server list, one
  row per network/server, OpenNap row grammar:
  ```
  [BitTorrent DHT]  router.bittorrent.com:6881   Ready (412 nodes)
  [eD2k]            eMule Security No1 45.82.80.155:5687   Ready (512341 users, 98123456 files) High ID
  [Kad]             (kad)                          Ready (firewalled: no, 1203 contacts)
  [Gnutella]        12 ultrapeers                  Ready (12 ultrapeers, leaf mode)
  [HTTP/Web seeds]  -                              Ready
  [eD2k]            DonkeyServer No2 ...           Waiting... (-2:30)                     (yellow)
  ```
  Buttons `Connect` `Disconnect` `Stop Attempts` `Add` `Edit` `Remove`; `Find .WSX`/`Import .WSX`/
  `Export .WSX` → `Find .MET` / `Import .MET` / `Export .MET` (server.met / nodes.dat import; the
  wording keeps the classic WinMX shape). Context menu identical incl. `View Server Messages` (eD2k server
  messages, tracker/DHT log).
  [iss-11] (#42) eD2k servers: OctoMX tries the servers with the most users first (two at once) and moves to a
  bigger one that accepts the login later (`leaving ed2k-rust for eMule Sunrise: more users search there`): the
  shared files are offered where most people search. `Connect` on a chosen server leaves the current one and
  tries the chosen one (obfuscated, then without, as eMule); while it does, the eD2k line reads `Connecting to
  <name>...`. A server the user chose is never left for a bigger one. If it fails, its row says why in red
  (`No answer to the login within 45 s`, `Refused the login: "<the server's message>"`, `Closed the connection
  before the login (...)`, `Not reachable (...)`), OctoMX goes back to another server and the eD2k line says so
  for 5 minutes (`Connected to eMule Sunrise (LowID); could not connect to <name>: ...`). A server that closes
  the connection within 30 s of accepting the login (full, a limit per address, a ban) is not dialled again at
  once: its row says `Closed the connection 0 s after the login`, it waits (1 minute, doubling, at most 30
  minutes) and the next servers are tried.

### 8.3 Shared Files
Unchanged (Share Folder / Unshare Folder / Refresh / Shared File Types / Scan For Media; columns
File Path / Size / Bitrate / Time / Freq). Shared files are published on all networks that support
publishing (eD2k/Kad, Gnutella, overlay; BitTorrent only for torrents we created/seed).
[hash-1] While shared files are hashed the status bar shows `Hashing 12 of 340: name`, with the
reason when it is held back: `(paused)`, `(slower while downloads run)`, `(slower while a download is
checked)`. A sixth button, `Pause Hashing` / `Resume Hashing`, is shown only then and while hashing
is paused: right of the 682-px band, in a narrow window the six buttons share the band. Settings ▸
Library ▸ Hashing: `Hashing threads` (1), `Hashing speed limit` (MB/s, 0 = none), `Hash slower while
downloads run or are checked` (on), `Pause hashing of shared files` (off).
[iss-64] The count is of the whole library: 340 = the files shared (the number `340 files shared` in the
first field), 12 = the place of the file being read among them (the files hashed before it, also in an
earlier session, and one). After a restart with 110 of 1001 files hashed it says `Hashing 111 of 1001`;
ten files added to 2,000 hashed ones: `Hashing 1991 of 2000` to `2000 of 2000`. It does not go back
while no file leaves the shares, and a changed file is not hashed until it is read again.
[iss-47] A shared folder that is not there (a disk or network drive that is not connected) is offline:
its row reads `<path> (not available)` with the tooltip `Not available now: its files are not offered
until the folder is back, and nothing of them is lost.` Its files are not offered on any network, but
their hashes, their shared-file torrents and the rest are kept; they are offered again, without being
read again, as soon as the folder is back (the library looks every 10 s). Unshare Folder still removes
it for good.
[net-611] **Networks per folder** (6.11; owner: per folder only, no switch per file). The context menu of a
folder row (one or several folders selected) has, after `Where Is This Shared?`, a sub menu `Networks` (tool tip
`Choose the networks the files of this folder are offered on. Sub folders follow it unless you set them on their
own.`) with one check box per network that serves files and is on in Settings (and any network a stored choice
names), in this order: `eD2k and Kad` (one switch: they send files the same way), `BitTorrent`, `Gnutella`,
`Soulseek`, `OctoMX`, `ed3k (preview)`; `(no network is on)`, disabled, when there is none. A box is ticked when
the network is on for every selected folder; a click sets it for all of them. Tool tips: ticked `The files of
this folder are offered on %1. Untick it to stop that at once. Others may still see the files for a while, but
cannot get them.`, unticked `The files of this folder are not offered on %1. Tick it to offer them there again.`;
added for eD2k and Kad `eD2k and Kad are one switch: they send files the same way.`, for BitTorrent `A finished
torrent with a file in this folder stops seeding, with all its files; a download goes on.` After a click the
status bar says `%1 is off for "%2" now. Others may still see its files for a while, but cannot get them.` or
`%1 is on for "%2" again: its files are offered there.` (several folders: `%1 is off for %n folder(s) now. Others
may still see their files for a while, but cannot get them.` / `%1 is on for %n folder(s) again: their files are
offered there.`). A choice equal to what the folder follows from above is not stored; the own choice of a sub
folder stays when the folder above changes. Uploads of a file that goes off end at once with `Stopped: its folder
is switched off for this network` (an ed3k upload whose file left the shared files ends at once too, with `No
longer shared`; before, it ended at the downloader's next request with `Protocol error`). A folder row's Path column names what is off: `<path> (not on BitTorrent, Soulseek)` (eD2k
and Kad are both named), `<path> (not on any network)`; its tool tip gets one line per folder that decides: `Not
offered on %1 (set for this folder).` or `Not offered on %1 (set for %2).` The Published column (state `Off`) and
Where Is This Shared? say for each such file `not offered: switched off for the folder %1`, or, when the same
content lies in a folder that is on and is offered from there, `not offered from here (switched off for the folder
%1); the same file is offered from %2`. A choice moves with its folder when OctoMX renames or moves it and when a
scan finds the folder again at another place in the shares (by its identity); it is kept while the drive is away;
when the folder is really gone the choice goes, with the status bar notice `The folder "%1" is gone, and so are
the networks chosen for it. If you moved it, choose them again at its new place.` Un-sharing a shared folder (the
folder menu's `Un-share Folder`, the menu of the `Unshare Folder` button, Settings ▸ Shared Folders, the Setup
Wizard) asks first, only when that forgets something (a network choice, or a file or folder un-shared below it
that no other shared folder holds): title `Un-share Folder`, text `Un-share "%1"?` and, after a blank line, `The
networks you switched off for it and the files you un-shared in it are forgotten.` (several: `Un-share %n
folder(s)?` ... `The networks you switched off for them and the files you un-shared in them are forgotten.`),
buttons `Yes` / `No`, default `No`. `Delete Folder...` keeps its own question. 6.10 ignores the choices and offers
every folder on every network; 6.11 applies them again at its next start.
[net-611] **BitTorrent follows the folder switch.** A finished torrent with a wanted file in a folder switched off
for BitTorrent is paused as for an unshared file: its uploads end with `Stopped: its folder is switched off for
this network`, the tracker hears `stopped`. Its row says `Complete, not seeding: its folder is switched off for
BitTorrent in Shared Files`, and the Published tool tip of its other files says `not seeding: its torrent also
holds "%1", which is in a folder switched off for BitTorrent, and a torrent is seeded with all of its files or not
at all.` Switched on again, it seeds. A torrent that is still downloading is not touched.
[seed-611] **A file and the torrent it came from.** A finished torrent of several files of which one left the
shared files does not seed (6.10 rule), and the Published tool tip of its other files now says why: `not seeding:
its torrent also holds "%1", which is no longer shared, and a torrent is seeded with all of its shared files or not
at all. Share "%1" again and this file is seeded too.` With `Also seed shared library files as torrents` on,
OctoMX makes no torrent of a file that a torrent in the session covers (with a row or not), nor of a file of a
private torrent, also after that torrent's row was removed with its files kept; a library seed 6.10 made of such a
file ends (its uploads: `Stopped: the file is offered with the torrent it came from`; why it is not seeded as its
own torrent: `offered with the torrent it came from`).
[seed-611] **A removed torrent goes on seeding** (6.11). A finished torrent removed from Transfers with its files kept
(Remove from the list, Clear Completed, the automatic clearing, the local API with `files=keep`) goes on seeding with
the torrent it was downloaded with, without a row, while all of its files are shared; it is outside the count of
torrents seeding at once, and the seeding limits apply to it. The Published tool tip of its files says `seeding with
the torrent it came from (its row was removed from Transfers), announced to %1 of %2 trackers` (`... announced to
the DHT`, `... no announce answered yet`). One of its files unshared: the whole torrent stops, and its other files
say `not seeding: its torrent also holds "%1", which is no longer shared ...` as above; shared again, it seeds again.
[mine-614] **Unsharing stops the torrent at once** (6.14). The rule above holds for a torrent with its row too, at any
moment and for every complete file the torrent serves, also one left unticked when the torrent was added again:
a file taken out of Shared Files (the file, its folder, a type or pattern rule, the folder no longer shared, BitTorrent
off for it) stops the torrent within about a second, also while it downloads more of its files. Its row says
`Stopped: "%1" is no longer shared on BitTorrent`; Resume leaves it stopped while the file is unshared; shared
again, the download goes on by itself (a row the user paused stays paused). A file that is only held back because
its own torrent is writing next to it is not "unshared": the library tells the two apart. The Published column of a
complete file left unticked says the state of its torrent (it is served by it). A file that a sharing rule shut out
before its download finished was never shared and does not stop the torrent (a download seeds what it downloaded;
BitTorrent off for the folder does stop it).
[mine-614] **A file that a download lets go of** (6.14) is not offered again with what the library knew of it before:
it is looked at first, off the main thread. With its size and time unchanged it is shown again at once, without being
read; changed, it stays out of every network's list until it is hashed again; missing, until the scan drops it. Until
then it counts as held for its download, so its torrent is not stopped as unshared; unsharing it still stops the
torrent at once. A reading that is refused for a moment (another program has the file open) is tried again after
1, 2, 4 ... seconds (at most 30 s apart); the hold ends when the file is gone or after five minutes of refusals.
A file under a shared folder that is away is not looked at: the scan that takes the folder back compares it.
A file of it deleted or changed: the torrent ends. A torrent with a file that was not shared at the removal ends
with its row, and its files say `not seeding: its torrent ended when its row was removed from Transfers, because it
also holds "%1", which is not shared. A torrent goes on without its row only while all of its files are shared.` (or
`..., which is in a folder switched off for BitTorrent. ...`). The same torrent added again takes its row back
without fetching anything. Torrents removed under 6.10 or older are not seeded this way.

### 8.4 Search
  The network rows start folded (their servers and peers open with the plus sign; owner's request:
  everything collapsed by default); a row the user opened stays open while it is refreshed.
* Keep all buttons and the legend. Network button: `All Available Networks` / - / `OctoMX Peer
  Network` / `BitTorrent (DHT)` / `eD2k Servers` / `Kad` / `Gnutella` (+ individual eD2k servers as
  `[eD2k] server name host:port`, mirroring OpenNap rows).
* File-type menu: [superseded by ui-f, see §8.11 "File types"] keep all entries; `Servers (.wsx)` →
  `Server Lists (.met .wsx)`; add `Torrents (.torrent)` just above `Any Non-MP3 File`. Colour Schemes
  (.clr) kept (we support .clr).
* Connection menu: keep the labels; meaning = estimated source bandwidth class (from overlay
  declaration, eD2k/Gnutella speed fields, or measured). For torrents use swarm health:
  `T3 or faster` ≈ ≥ 50 seeds ... `14.4K or faster` = any.
* Columns (keep names and widths):
  * `File` name; `Bytes` size; `Time`/`Bitrate`/`Freq` from metadata (ID3/eD2k tags/Gnutella
    XML), blank if unknown.
  * `User`: single source = user/peer name (`name_12345`, eD2k nick, `192.0.2.4:4662` if none);
    grouped = `<n> users` = number of distinct sources. For a torrent, the group row shows
    `<seeds+peers> users` and children are *networks/trackers* (`DHT`, `tracker.example:80`) rather
    than individual peers (do not list hundreds of peers).
  * `Speed`: single source = connection class as now (`Cable`, `DSL`, `Unknown` ...) with the same
    colours; grouped = `<hi> + <lo>` = fast + slow sources; torrent group = `<seeds> + <leechers>`
    (green + red), visually identical to the original WinMX.
  * `Ping`: RTT in ms where we can ping (overlay, eD2k, Gnutella), `?` otherwise.
  * `Status / Server`: single = `<free> of <slots> available` / `<q> in queue (0 of <n>
    available)` (eD2k queue rank, Gnutella busy, overlay slots); torrent = `<seeds> of <total>
    available` coloured by the same ≥2 / 1 / 0 rule; for server-based results the server, as with
    OpenNap: `[eD2k] server name`.
  * Group keys: same hash (eD2k/ED2K hash, BTIH, SHA1/TTH for Gnutella, overlay hash). Cross-network
    merge when hashes are known to match (e.g. eD2k hash + BTIH via metadata) → one group, children
    from several networks (this is exactly the "multi-point download").
* `HASH>` line accepts `ed2k://`, `magnet:` links and raw hashes.

### 8.5 Chat
* Tab `WinMX Peer Network` → `OctoMX Peer Network` (our overlay rooms; room name `<name>_<12 hex>`
  where the hex is the host's overlay ID suffix). `List Channels` menu lists our overlay plus, if we
  ever add them, IRC/Gnutella chat networks as `[Net] host:port` rows. All commands, colours and
  menus unchanged; `/commands` implemented by the room host per §3.3.2.
* User list Speed column = declared connection type (our overlay carries it).

### 8.6 Hotlist / Ignored
Unchanged. `Temporary` = people you messaged; `Online`/`Offline` = permanent contacts (we *can*
make overlay contacts permanent, keep the sections; the original WinMX's "temporary only" limitation
no longer applies). Entry template `<user> <network>`: network = `OctoMX`, `eD2k`, ...

### 8.7 Transfers
* Buttons unchanged. `Auto Find Sources - 10m` = re-query DHT/servers/overlay for sources every n
  min; `Auto Enter Queue - 100` = enter remote queues up to rank n (eD2k queue rank, overlay
  queues); for BitTorrent ignored (always "enter"). `Purge Users` removes dead sources; `Retry`
  reconnects a source.
* `User  -  AFS  -  AEQ` column unchanged. Children of a torrent download are **networks/trackers +
  top peers** (max ~10 visible, rest summarised as `+ 37 more peers`).
* Status mapping (keep the original WinMX strings and colours):
  `Finding sources...` (no peers yet / DHT lookup), `Waiting for Network Reply...` (tracker/DHT
  announce or eD2k callback pending), `Connecting to Remote User`, `Waiting for incoming
  connection...` (eD2k callback / overlay push), `Connected, Negotiating...` (BT handshake/
  bitfield), transferring = progress bar, `Remotely Queued <n>` (eD2k QR n; BT: choked but
  interested → `Remotely Queued`), `Busy (<n> Users in Queue)` (queue longer than AEQ),
  `Locally Queued` (over Max total downloads / per user), `Timed Out (...)`, `Connection Refused`,
  `File/User Unavailable` (source no longer has it / tracker 404), `Disconnected`, `Connection
  Reset by Peer`, `Both Users Firewalled` (both Low-ID / both NATed without relay), `File Mismatch
  (002/004)` (hash check failed, piece/part retried), `Complete`. Add only if needed: `Paused`
  (white), `Seeding` (blue, same as Complete, for torrents still uploading after completion: [iss-47] round 3, not a
  state of its own; the row stays `Complete` and its text says it: `Complete, seeding`, `Complete, paused`,
  `Complete, not seeding: <why>`),
  `Checking...` (yellow, hash check).
* Upload list: one row per remote peer actually receiving data (BT unchoked peers, eD2k upload
  slots, overlay/Gnutella uploads); `Queued` rows = eD2k/overlay queue entries.
* Status line strings unchanged.

### 8.8 Bandwidth
Keep the two graphs and the eleven colour slots; relabel the four WPN series (labels appear only in
Settings ▸ Appearance ▸ Bandwidth Window and in tooltips):
`WPN Primary` → `Overlay Routing`, `WPN Packets` → `DHT/UDP Packets` (BT DHT + Kad + overlay UDP),
`WPN Incoming Sec` → `Incoming Peers`, `WPN Outgoing Sec` → `Outgoing Peers` (protocol overhead of
peer connections), `OpenNap Traffic` → `Server Traffic` (eD2k servers, trackers, Gnutella
ultrapeers), `Uploads`/`Downloads`/`Other` unchanged.

### 8.9 Settings
* Tree labels: keep all. `WinMX Peer Network` → `OctoMX Peer Network` (Preferred Peer Cache = preferred
  bootstrap region; Allocated Bandwidth = overlay routing budget; search thread priority/duty cycle
  unchanged). `OpenNap Networks` → `Other Networks` (Default Login = default nick for eD2k/Gnutella;
  password; login timeout; "Limit simultanious connection attempts to"; "Do not import raw IP
  addresses from WSX files" → "...from server lists").
* Internet Connection ▸ Connection Type list unchanged (it is the speed class we announce).
  Incoming TCP / UDP pages: same texts; ports become our listen ports (one TCP + one UDP shared by
  all protocols, defaults 6699/6257 as in the original WinMX) plus an optional "Use UPnP/NAT-PMP" check
  (new, below the radios).
* File Transfers/Queuing/Throttle/File Launching/Misc/Appearance/Library/Channels/Search: unchanged.

* [str-1, api-2] Other Networks ▸ **Local API** (new page, last child of Other Networks; called Streaming API
  until 5.9): group `Local API (for players and other programs)`: `Switch on the local API` (off), `Port`
  (17580), `Allow other devices on my network` (off), [api-2] `Programs may delete downloaded files` (off:
  a program can take a download off the list, its files stay), `Access token` (read-only edit) with `Copy`
  and `New`, `Address` (read-only, the base address) with `Copy`, a two-line state (`Off: nothing listens.` /
  `Listening on 127.0.0.1, ::1, port 17580.` / `Port 17580 is in use by another program: the local API does
  not listen. Choose another port.`); group `Stream Cache (in the incomplete folder)`: `All stream caches at
  most [4096] MB`, `Delete unread streams after [240] minutes`, `Keep what was streamed as a download` (off);
  a closing line (`Off by default. A program with the token can search, stream, download any file into the
  incoming folder, and pause or remove downloads (their files only with the box above).`). Every change applies at once. The calls are in docs/API.md.
* [str-1] Transfers: a stream is a download row whose status starts with `Streaming:` (`Streaming: 1
  player, 10.2 MB buffered ahead`, `Streaming: a player waits for the bytes at 512.0 MB`, `Streaming:
  paused by the player, ...`, `Streaming: idle, no player (the cache goes in 3 h 59 min)`); Pause and
  Cancel work on it as on any download (Cancel deletes its cache, never to the trash). `Verify File` and
  `Restart Download...` are greyed for a stream row, the tool tip says why (its blocks are checked as they
  arrive; stop it and select the result again).

### 8.10 Things to keep identical even if "meaningless"
`Float/Dock`, the news bar, `Scan For Media`, `Ping` buttons, the three-colour legend, the chat
warning, `__INCOMPLETE___` prefix (we may use our own temp names, but show WinMX-style names in the
delete dialog), the exact status-bar strings.

### 8.11 Owner-requested modernisations (ui-e, 2026-11-21), deliberate deviations
Fidelity checks must treat these as intentional (the classic forms stay reachable where noted):
* **Page button order (owner's choice)**: `Networks`, `Shared Files`, `Search`, `Transfers`,
  `Bandwidth`, `Chat`, `Hotlist` (WinMX 3.53: Networks, Shared Files, Chat, Search, Hotlist, Transfers,
  Bandwidth). Ctrl+1...7 and Ctrl+Tab follow the new order (Ctrl+7 = Hotlist pane).
* **Sizes**: "Bytes" columns are "Size" with human-readable values (`45.7 MB`, `1.16 GB`, 1024-based,
  three significant digits), transfers `12.4 of 45.7 MB`, rates `47.1 KB/s` (column "K/s" → "Rate"),
  Time Left `4 min 34 s` / `3 h 12 min`, status lines `... at 449 KB/s total`, `74 files shared (3.20 GB)`,
  Bandwidth axis in KB/s / MB/s. Exact count in the tooltip. Settings ▸ Appearance ▸ Interface ▸
  "Show exact byte counts" restores every classic text (headers Bytes / K/s / Speed included).
* **Search columns**: File | Size | Time | Bitrate | Freq | Network | Peers | Status. Network = the
  networks that have the file (`BT`, `eD2k+Kad`, `BT+Gnutella`, `OctoMX`; index-only `LimeTorrents (BT)`),
  Peers = one sortable number (unknown `?`, sorted last), Status keeps the detail (`6 seeds, 4 peers`,
  `348 of 403 available`; source rows add the declared line type and ping). The classic User / Speed /
  Ping columns are optional (header right-click ▸ column chooser) and hidden at first; "Status / Server"
  is "Status".
* **Transfers**: the "Speed" column is "Network" (`BT+eD2k` on file rows, `eD2k, VDSL` on source rows);
  file rows count users from `sourcesTotal` (network / channel / "+ N more" rows are not users);
  completed downloads have "Open File" (default, = double-click; a bundle opens its folder) and
  "Open Containing Folder" at the top of the menu; "Copy Link" is "Copy Magnet Link" / "Copy ed3k Link" / "Copy ed2k Link"
  / "Copy Name" (also in Search and Shared Files).
* **Every list**: header right-click = column chooser + "Reset Columns"; columns stretch with the
  window (File takes the slack) until a column is resized by hand, then the layout keeps its
  proportions; type-to-filter box (Ctrl+F) on Search results, Shared Files, Browse, channel list;
  tool tips with the full text of elided cells. [ui-g: see "Columns fill the list" and "Filter
  results" below.]
* **Rows A / B**: the seven page buttons share the window width (94 px at the classic 682-px band,
  at most 150 px); the news bar fills row A up to Ignored / Settings / Help, which end with row B.
  [lang-3] In a translation a page button whose name needs more than its even share gets it from the
  buttons with spare room (which stay even among themselves); the row ends where it ends, and English,
  or a row whose names fit, keeps the even row.
  Tab strips offer the window width before their slots shrink.
* **Interface scale** (Settings ▸ Appearance ▸ Interface, wizard page 1): Automatic (the display's
  scale setting; 125 % / 150 % on a ≥ 2560 / ≥ 3200-px screen at 100 %; [iss-1] on X11 / Wayland at 100 % also
  the scale Windows recommends for the panel's pixel density, pixels per inch / 105 rounded to a choice, so a
  15.6-inch 1920x1080 laptop gets 125 % as on Windows; a Wayland compositor that scales by itself, 200 % or
  fractional, decides alone: nothing on top), 100 ... 300 %. 100 % is the
  pixel-exact classic layout; above it fonts are antialiased (ui/smoothFonts) and drawn from outlines.
* **Search box**: a drop-down arrow (and Alt+Down / F4) with the recent searches and
  "Clear Search History"; Ctrl+V outside the text boxes downloads a pasted link.
* **Feedback**: a bundle whose file list is unknown fetches its list first and asks for its files
  ([ask-files], below; with `transfers/askTorrentFiles` off it starts downloading at once and files can be
  chosen later with Select Files...); refused actions say why in the status bar / a message box; a completed
  download shows a tray notification (ui/notifyDownloadDone).
* **Icons and logo**: original pixel art in the same subjects and palette (not copies of the original
  bitmaps); drawn again at every interface size.
* **Connection Test** [diag-1] (not in the original WinMX; the owner asked for "a section where to check if the
  ports are opened / upnp working / forwarding working"): `ConnectionTestDialog`
  (`src/ui/dialogs/connection_test.*`), a non-modal classic gray window, default 760 x 540 design px
  (minimum 620 x 400, fits 800 x 600), one per application. Top: a 12-px lamp in the summary colour and
  the bold summary sentence; below it the last-test / progress line (progress bar on the right while
  testing). Black tree list (`diagList`, MxListView tree mode) with the columns `Check | Result |
  Details`, grouped General / one group per network / one group per unfinished download ("Download:
  <name>"); group rows bold, the group result runs on over the empty Details cell. Colours from the list
  palette: PingGood green = fine, PingMedium yellow = works with limits, PingBad red = broken, ListText
  white = unknown, InactiveText gray = off. Below the list a read-only text box (`diagExplain`) with the
  selected row in plain words and what to do. Then the check box `Hide my IP addresses (window and report)`
  (diag/hideAddresses, default on; [ui-h] masks the list and the explanation too, not only the report) and the buttons, right-aligned: `Test Now` (becomes `Cancel Test`
  while running), `Check Ports Online` (tooltip names the public checker; only asked on this press),
  `Copy Report`, `Save Report...`, `Open Log Folder`, `Close`. Entry points: `Connection Test...` in the
  Connection Status box of the OctoMX Peer Network tab (below the detail text, right) and at the end of
  the Other Protocol Networks button row (right-aligned when there is room); Settings ▸ Internet
  Connection under the four jump buttons (the restart note moved down one button pitch); Transfers
  download menu `Why Is This Slow?...` (opens the window on that download); the status cell tooltip of a
  download row ends with its one-sentence diagnosis. The wizard's Test Port first checks the port is
  free, then asks the router to forward it and (TCP) the public checker.
* **File types** [ui-f] (owner: "add possibility to search for all files type and update the extension
  list of the different types. Audio is not just mp3 ... video should contain also mp4, mkv"): one
  extension table in mxapi (`mx::extensionsForMediaType()`, `mx::mediaTypeForFileName()`, no extension in
  two types) feeds every label, filter and shared-type group. The file-type menu replaces the 2001 one:
  `All Files` / `Audio (.mp3 .flac .m4a .ogg ...) ▸` (Any Bitrate / (separator) / Bitrate at least ▸ / equal to ▸ /
  at best ▸, for all audio) / `Video (.mkv .mp4 .avi .mov ...)` / `Pictures (.jpg .png .gif .webp ...)` /
  `Documents (.pdf .epub .docx .txt ...)` / `Software (.exe .msi .apk .iso ...)` (installers, packages and
  disc images) / `Archives (.zip .rar .7z .tar ...)` / `Disc Images (.iso .img .bin .cue ...)` (added on the
  owner's request: a subset of Software, asked from every network and filtered by extension) / `Torrents (.torrent)` / (separator) / `MP3 only (.mp3) ▸` (the
  classic bitrate submenus) / `Lossless audio (.flac .wav .ape .alac ...)` / `Server Lists (.met .wsx)` /
  `Colour Schemes (.clr)` / (separator) / `Custom Extensions...` (small input box, space or comma separated,
  remembered in search/customExtensions; button `Custom (.mkv .srt)`). Labels show the first four
  extensions then `...`; the tool tip and the status bar (on hover and on choice) list them all. Dropped:
  `MP3/OGG Audio`, `OGG Audio` (→ Audio), `Text`, `HTML` (→ Documents), `Archive (.zip .iso .rar .exe)`
  (→ Archives), `Audio (.wav .au .aif .midi .mpc)` (→ Audio), `Any Non-MP3 File`, `Any File / Bitrate`
  (→ All Files). Button texts: `All Files`, `Audio (.mp3 .flac .m4a ...)` (as many extensions as fit),
  `Audio - At least 192 kbps`, `MP3 only - Any Bitrate`. The quick-button row is `All | Audio | Video |
  Pictures` in the classic 165 px (30 / 44 / 44 / 47 design px); the button of the current filter is
  latched (pressed, the dither face of "Available Files On Top"); Audio = all audio (the presets of
  Settings ▸ Search ▸ File Type Buttons still choose any entry). search/defaultType and the presets
  store codes (`any`, `audio`, `audio:min:192`, `mp3:eq:128`, `video`, `lossless`, `custom:mkv,srt`);
  every older text / code is converted once. Shared File Types has the same nine groups (Audio, Video,
  Pictures, Documents, Software, Archives, Torrents, Server Lists, Colour Schemes) instead of the eight
  of 3.53; the old ids keep sharing what they shared (mp3 / ogg / other audio → Audio, archive →
  Archives + Software, documents and torrents while "files of all other types" is on). The filter
  rule (`mx::hitMatchesFileType()`, used by the core, every network and the merged list): a file by
  its extension; a torrent / bundle by its index category, else by the type with the most bytes in
  its file list, else by its name's extension, else by strong words of its name (release tags such as
  1080p / x264 / S01E02 / 320kbps / lossless, extensions written as words: "Sintel 872p mp4", "[FLAC]");
  a type still unknown is kept by Audio / Video / ... (a torrent called just "Sintel" may be anything)
  but a plain file without a known extension is not; the
  extension entries (MP3 only, Lossless, Disc Images, Custom, Torrents, Server Lists, Colour Schemes) need the
  extension (a bundle: a listed file, else the name, an extension written as a word, else a matching
  category).
* **Close and minimise** [post-1] (owner: "minimize to icon only if the user wants (with X), with -
  just reduce to icon normally"): the minimise button is always an ordinary minimise to the taskbar
  (misc/minimizeToTray is read from old profiles but has no effect and no check box; "Always start
  minimized" also minimises to the taskbar, only the autostart `--minimized` start goes to the tray).
  The close button follows Settings ▸ Miscellaneous "When main window closed:" `Prompt` (default) /
  `Keep running in tray` / `Exit`; without a system tray it always exits (after the "active downloads"
  question), never leaving an invisible program. The close prompt (§5.5) reads `Exit OctoMX`
  (preselected, first) / `Keep running in the tray` / (downloads running) `Exit when downloads have
  finished`, check box `Do not ask again`. Tray and system menu "Hide" still hide to the tray on
  request.
* **Colour theme** [post-1] (owner: "add possibility to switch color theme from dark to light"):
  Settings ▸ Appearance starts with `Color theme:` and a drop-down `Dark (classic)` (default) / `Light`
  / `Follow system` (ui/colorTheme); the rows below moved down 28 px and "Search For Color Scheme
  Files" is one button high. Quick entry without touching the button rows: `Color Theme ▸` in the tray
  menu (after Reset All Windows) and a right-click menu on the Settings button (`Settings...` /
  `Color Theme ▸`; a left click still opens Settings). The theme changes every list, chat view, filter
  box, graph and legend swatch of every window at once and is remembered; the gray chrome, the
  tooltips and the Networks status lamp stay the same. Light = white lists, black text and a darker
  counterpart of each state colour (at least 7:1 on white, 4.5:1 on the #d0d0d0 selection; table in
  `mx::colorSchemePreset(true)`); colours the user changed are kept when the theme switches. The two
  "Load Standard ... Defaults" buttons choose the theme and reset every colour.
  [theme-1: replaced by the themes below; `Dark (classic)` is the theme Classic, `Light` is Classic
  Light, ui/colorTheme is kept as a hidden alias of ui/theme.]
* **Themes** [theme-1] (6.00; user guide: docs/THEMES.md): a theme is one `.octotheme` file (a zip
  holding `theme.ini` and optional PNG and WAV files; font files in it are not used, see THEMES.md) that changes the chrome colours, the
  list and chat colours, the shape (classic or flat bevels, outline width, corner radius, flat list
  headers, thin scroll bars, extra row height), the three Appearance fonts (fonts installed on the computer) and smooth edges, any icon
  by name, pictures behind the button strip, the empty part of the lists, the news bar and the About
  box, and the three alert sounds. Built in: `Classic` (default for new and updated profiles, pixel
  for pixel the look of 5.x), `Classic Light`, `Modern Dark`, `Modern Light` (flat, the system font).
  Settings ▸ Appearance starts with `Theme:` (ui/theme, default `classic`): the themes by name and
  `Follow system` (Classic or Classic Light by the system's light / dark setting). The two `Load
  Standard ... Defaults` buttons choose Classic / Classic Light and reset every colour. New page
  Settings ▸ Appearance ▸ Themes: the list (Theme, Author, Kind: Built in / Installed / Damaged, the
  one in use marked `(in use)`), a preview (the theme's preview.png or a sample drawn from its colours
  and shape) with its description, `Apply` (double-click too), `Install From File...`, `Remove`
  (installed themes only), `Open Themes Folder` (<profile>/themes), `Export Current Look As Theme...`
  (name and author asked, the look with the user's own colours and fonts), a line that counts the
  colours and fonts the user changed and `Reset To Theme`, and how to get back (tray menu, `--theme
  classic`). The tray menu and the Settings button's right-click menu have `Theme ▸` (the built-in themes, a
  line, the installed ones marked `(installed)`, a line, `Follow system`). A theme from someone else that was just applied asks `Keep This Theme?`
  (`Keep` / `Go Back (15)`, going back by itself after 15 seconds; hidden ui/themeToConfirm holds the
  theme to go back to while the question is open, so a start after OctoMX ended during it goes back
  and says so in the status bar: "OctoMX ended before the theme <name> was kept: the theme you had
  before is back."). A `.octotheme` file opened from
  outside (double-click, command line, dropped on the main window, the macOS Finder; a running
  OctoMX takes it over) shows name, author, preview, description and any notes (hard-to-read colours)
  and asks `Install and Use` / `Cancel`. Switching keeps every colour and font the user changed: OctoMX records
  them (hidden ui/themeOwn) when they are set, whatever the value, and only `Reset To Theme`, a page's
  `Reset` or the reset of one setting (Advanced) gives them back to the theme (a 5.x profile: decided once by what
  differs from the table its colours were made for). Command line `--theme <id | file | folder>`:
  an id is chosen (`--theme classic` is the way back and reads no installed theme), a file or folder
  is shown for that run only and nothing of it is ever stored: in such a run `Reset To Theme` and a
  page's `Reset` give the stored settings the values of the stored theme (ui/themeApplied) while the
  screen keeps showing the file's theme, and the Themes page says so in place of the way-back line
  ("A theme file is tried in this run and nothing of it is stored. Reset gives your settings the values
  of <theme>."); choosing a theme ends the trial. Every text of a theme (name, author, description,
  notes, the reason it is refused) is shown as plain text, in one line, without control characters,
  blank fillers or piles of accents; a right-to-left name is isolated so it cannot reorder the words
  around it. `Install From File...` takes the same way as a double-click: the file is read once,
  checked, shown and those bytes are installed. A zipped folder (theme.ini in the archive's only
  folder) is read as a theme; a refused picture is reported with its file, the reason and "Saving the
  picture again with any picture program makes a file OctoMX reads". An installed theme never gets a built-in id, `system`
  or a Windows device name as its id (it gets `-user` after it), and never another installed theme's
  id: only a theme of the same own id is replaced (the question then says "It replaces the installed
  theme <name> by <author>."), any other gets a free `-2`, `-3` ...
* **Help button** [post-1]: a click pops a small menu `About OctoMX...` (bold default) / `Check for
  Updates...` (F1 still opens About directly); the About box has `Check for Updates...` left of OK.
  The update box is a classic message box titled `OctoMX`: "OctoMX 6.00 is available (you have 5.15)."
  with the first lines of the release notes as plain text and `Open Download Page` / `Remind Me Later`
  / `Skip This Version`. Settings ▸ Miscellaneous ▸ System Integration has an `Updates` group with
  "Check for a new version at start (at most once a day)" (updates/checkAtStart, default on).
  [upd-1: extended by "Updates that install themselves" below; this box stays as the
  `notify` mode and as the fallback whenever OctoMX cannot install a release itself.]
* **Updates that install themselves** [upd-1] (owner: "update should be automatic if possible,
  without manual download"): the `Updates` group now holds four radios for updates/mode, each with a
  tool tip: `Install new versions automatically (recommended)` (auto, default) / `Ask before
  downloading a new version` (ask) / `Only tell me, I install it myself` (notify, the classic box) / `Do
  not check at start` (off). A profile with the earlier check box off gets `off` (migrated once).
  auto: the start check downloads a newer signed release quietly, then a small box titled `OctoMX`
  (information icon, plain text) says "OctoMX 6.00 is ready to install (you have 5.15)." with the
  first lines of the release notes, "The download was checked against the OctoMX release
  signature.", with running downloads "Your 3 running downloads continue after the restart.", and
  `Restart Now` (default) / `Later` / `Skip This Version`; Later (also Escape or the close button)
  installs it when OctoMX is closed and a tray balloon says so once. ask, and always for Help ▸ Check
  for Updates...: "OctoMX 6.00 is available (you have 5.15)." with `Update Now` (a box with a progress
  bar, `Hide` / `Cancel`, then the ready box) / `Remind Me Later` / `Skip This Version` and `Open
  Download Page` as a link below the text. When the program cannot install a release itself (not a
  published package, a folder it cannot write, a release without signature, a download or check that
  failed), the classic box appears with the reason above the last line. The first start after an update
  shows "Updated to OctoMX 6.00 (from 5.15)." with `What's New` (the release page) / `OK`. The About
  box has one line under the description: "OctoMX 6.00 is up to date." / "OctoMX 6.01 is available
  (you have 6.00)." / "... is ready to install ..." / "..., not checked for updates yet.".
  Deviations: these boxes are not part of WinMX 3.53 (it had no updater); they are drawn as classic
  message boxes with our own buttons. Deliberate choices: the staging folder is inside the program
  folder (`.new-<version>`, same volume, only the program folder must be writable) instead of next
  to it; the restarted program gets the same options but not the links of the first start (they were
  added already).
* **Installed by a system package** [pkg-1] (the .deb puts `system-package.txt` into /opt/octomx):
  the package manager installs new versions. Check for Updates and the start check (in every mode but
  off) show the classic box with the reason "This OctoMX was installed by a system package (apt), so
  the package manager installs new versions: OctoMX does not download or replace its own files. Use
  the system's software updates, or in a terminal:" and the command `sudo apt update && sudo apt
  upgrade`, then "Open Download Page shows the release in your web browser."; nothing is downloaded.
  The Updates group shows `Install new versions automatically (recommended)` and `Ask before
  downloading a new version` disabled, with the tool tip "Not available: this OctoMX was installed by
  a system package, so the package manager installs new versions. OctoMX only tells you about them.";
  `Only tell me, I install it myself` is selected whenever the mode is not off (the stored mode is
  not changed, so a copy that is not packaged keeps it), and a note below says "Installed by a system
  package (apt): its package manager installs new versions." (tool tip: the command).
* **Language file** [ui-g] (owner: "Load Language From File..." did nothing): Settings ▸ Appearance
  `Load Language From File...` takes a Qt translation (`.qm`, filter `Qt Translation Files (*.qm)`), stored in
  misc/languageFile and installed with QTranslator at start (before any window). A file that is no
  translation is refused with a message and the setting keeps its value. The original WinMX 3.x `.lng`
  format is not read (dropped from the filter). docs/TRANSLATING.md explains how a translation is made.
* **Languages** [lang-1]: OctoMX ships translations (translations/octomx_<lang>.ts, embedded with Qt's own
  qtbase translations). misc/language = `system` (default for new and existing profiles: the system's
  language when shipped, else English), `en` or a shipped code. Chosen in Settings ▸ Appearance (`Language:`
  list, which replaces `Reset Language To English`) and on the first page of the Setup Wizard (preselected
  from the setting). A loaded file wins while it is set; choosing an entry of the list clears it. A new
  language takes effect at the next start (about 2,400 texts are set when the windows are built, and a
  rebuilt window would lose searches and chats): the change is stored, and a question
  `OctoMX shows its texts in <language> after a restart. Restart now?` offers `Restart Now` (the same program is
  started first with the same options, without `--language` / MX_LANGUAGE, and waits; then the normal safe
  exit. When it cannot be started, a message `OctoMX could not start itself again, so it keeps running.`
  says so and OctoMX keeps running) and `Later` (the restart notice of
  Settings lists it). On the first start the wizard shows itself again at once in the chosen language (no
  other window exists yet); from Settings ▸ `Setup Wizard...` the same question follows Finish. Numbers,
  dates and times follow the system's regional format in every language; words and units follow the
  language. `--language <code>` (also `system`, `pseudo`), the environment variable MX_LANGUAGE, and a
  script whose first command is `language <code>` choose the language of one run without storing it;
  the script verb `language <code>` checks it. When a translation is longer than the English text, the
  window makes room by itself (src/ui/kit/fit_layout.h); the English layout never changes.
* **No third-party sites as ours** [ui-g] (owner: "We should not have any link pointing to winmx.com
  that is not our"): every link the program shows for help or news points to the project page
  https://github.com/robtacconelli/OctoMX (Appearance: "For more information about language files,
  visit:"); the demo data uses our own names (room `OctoMX Help`, bots `HelpBot` / `NewsBot`, links to the
  project page). Functional endpoints the user can change stay (eD2k server.met / nodes.dat sources,
  GWebCaches, trackers, DHT routers, the port checker named in the Connection Test).
* **ed3k (preview)** [ed3k-1, ed3k-12] (issue 1; not in 3.53): Settings ▸ `ed3k (preview)`, one group
  `ed3k Network (preview)` with a line that says it is a preview whose rules are a draft, `Enable ed3k (preview)`
  (ed3k/enabled, on by default from 6.02; a value the user stored is kept), `UDP port` with
  `(0 = same as the eD2k TCP port)` (ed3k/port, 0 by default), `Your own first nodes (ed3k:node links,
  separated by ;)` (ed3k/nodes), `Node list sources (ed3k:nodes links, separated by ;)` (ed3k/nodeSources: the
  ed3k:nodes links the user accepted), `Find nodes through eD2k users who also run ed3k` (ed3k/seedFromEd2k, on),
  `Act as an ed3k router`
  (ed3k/router, on; it takes effect only while the node is reachable from outside, and then keeps part of the
  network's index, relays for users behind routers and probes their ports, within limits on memory and
  bandwidth) and `Keep an index for other ed3k users` (ed3k/indexNode, off). The network appears as
  `ed3k (preview)` on the Networks page, in the search's network menu, in results and transfers as `ed3k`,
  and as the box `ed3k (preview, its rules can still change)` in the Setup Wizard, which `Recommended settings
  (everything on)` ticks like the others. Networks ▸ Import .MET also reads an ed3k node list (`.ed3knod`;
  filter `Server and node lists`). Its row says `Looking for nodes...` until a node answers; the Connection
  Test's row `Nodes` says why (no notice, no dialog). A pasted, dropped or opened `ed3k:node` link joins the
  first nodes (status bar); an `ed3k:nodes` link opens the question `ed3k Node Lists` ("Fetch ed3k node lists
  from <host> when ed3k finds too few nodes?", buttons `Use This Source` and Cancel) and is kept only after
  `Use This Source`; the local API and the command line without a window refuse both.
* **Gnutella encryption** [enc-1] (owner: "encryption/obfuscation ... must be actived by default ...";
  later narrowed to "just Gnutella could be a good idea to add encryption"): Settings ▸ Gnutella, group
  Gnutella Network, a combo `Encryption` (`Prefer encryption` default / `Require encryption` / `Disable
  encryption`, key gnutella/encryption = enabled / forced / disabled, like BitTorrent's) with a tool tip
  saying what TLS protects and what not. No wizard step and no global encryption setting (owner's
  choice). Connection Test: every network group gets a row `Encryption` / `Obfuscation` (BitTorrent
  `12 of 30 peers encrypted`, eD2k `Server link obfuscated` + peer figures, Kad packet figures, Gnutella
  `TLS on 1 of 3 ultrapeer links` + transfer figures, OctoMX / Rats `Always on`, web indexes `HTTPS for
  6 of 6 indexes`). Gnutella source and upload rows add ` [TLS]` to the client name (User column tool
  tip), as eD2k rows show `[obf]`; BitTorrent rows already show `uTP (encrypted)` in the Network column.
* **Web indexes that fail** [small-604] (issue 52): the Networks row of an index says what can be known,
  `nyaa.si (timed out, not reachable from this connection)`, `(HTTP 403, refused by the site's bot
  protection)` (a `cf-mitigated: challenge` or DDoS-Guard answer), `(HTTP 403, refused by the site)`,
  `(HTTP 451, blocked for legal reasons)`, `(HTTP 503, error of the site)`; the Connection Test row
  `Index <name>` says `Not reachable` / `Refused` / `Fails` with an explanation for each kind. An index
  whose last request failed is left out of searches; one probe asks it again when its wait ends (30 s,
  doubling, at most 6 hours), and an answer brings it back. Connect on its Networks row asks it at once.
  While no enabled index answers at all (each one "not reachable": the computer has no connection), it
  is our connection: no wait grows past 2 minutes and a search asks every index; the first answer of any
  index asks the others at once. A start of the network (also the restart for a new adapter or
  connection setting) asks every failing index once.
* **Columns fill the list** [ui-g] (owner: "the columns have to occupy the entire width, without
  leaving white space on the right"): in every MxListView the visible columns end exactly at the right
  edge of the viewport, at every size and scale, and there is never a horizontal scroll bar. Dragging a
  column border makes the columns to its right give or take the difference in proportion (each keeps
  20 design px, or its default if smaller); the last border moves the last two columns; when the others
  cannot give more the drag stops. Hide / show / reorder / Reset Columns, window size, splitters, the
  Hotlist pane and the vertical scroll bar keep it; layouts stored earlier with a gap or an overflow
  are scaled to the width when loaded (proportions kept). The Search list no longer keeps the
  WinMX 3.53 strip of 29 px for the scroll bar right of Status (qa-1 measured it on search_idle_354b4):
  the columns reach the edge with or without the scroll bar. Cause of the owner's gap: before this a
  border dragged to make a column narrower (or an old layout stored in pixels) left the rest of the row
  empty, and that layout was saved as fractions that no longer added up to the width.
* **Filter results** [ui-g] (owner: "possibility to sub-search ... like emule does"): every Search
  tab has an always visible row `Filter results: [ words, -exclude, "a phrase" ] [Clear]  37 of 165
  shown` directly above the result list (beside the colour legend when the window is wide enough, else
  its own slim row under the legend). Words must all appear, `-word` hides rows with that word, quotes
  make a phrase, any case; it looks at the file name, User, Network and Status (so "BT", "eD2k", "flac"
  work); a file row stays when one of its source rows matches. Live while results arrive, per tab, kept
  when sorting and by a new search in the tab; the status bar says `37 of 165 results shown (Filter
  results: ...)`; hidden rows are deselected, so Download acts only on what is shown; the tab's CLEAR
  bar and the Clear button empty it, Esc in the field too, Ctrl+F jumps to it, Enter goes to the list.
  The channel list keeps its classic Filter well as its always visible filter (Ctrl+F now goes there);
  Shared Files and Browse keep the Ctrl+F bar, with the same matching rules.
* **Search form** [ui-g] (owner: "Artist and / or Title must be in that way only when Audio is
  selected ... restructure the search section because we've plenty of space with bigger
  resolutions"; earlier "add also archive and cd-image"): the label above the two keyword lines follows
  the file type: `Artist and / or Title` (audio, MP3, lossless), `Title of the film or show` (video),
  `Words in the picture's name`, `Title or author` (documents), `Program name` (software), `Name or
  words` (archives, disc images, torrents), `Server list name`, `Colour scheme name`, `File name or
  words` (All Files, custom). Both lines are keywords that must all appear (the second may hold a link or
  a HASH> line); outside audio the second line shows the grey hint `more words (optional)`. From a page
  width of 975 design px the form is wide: the left block grows by 266 px (wider keyword lines and
  network / connection menus) and the quick types row reads `All | Audio | Video | Pictures | Documents |
  Software | Archives | Disc Images` (70 / 60 / 60 / 76 px) before the type menu button (which still
  offers every choice); the button block keeps its 3.53 grid and moves right with it. Below 975 px (800 x
  600) the classic rows stay. At 1024 x 768 the form is therefore wider than the 3.53 reference.
* **Tool tips** [ui-g] (owner: "for each button ... add tooltips to explain the user what the action
  does"): every button of every page, pane, floating window and dialog, the non-obvious check boxes and
  radios, and the context-menu entries that need it say in one or two plain sentences what happens
  (menus: QMenu tool tips plus the same text in the status bar while hovered). Long tips are wrapped at
  320 design px and shown below the widget, never over it, in the classic yellow tip.
* **Hotlist** [ui-g]: an empty Hotlist shows one grey line of help in the list (`Right-click a user
  in a chat room, a search result or Transfers and choose Add To Hotlist ...`); a user added while online
  shows Online at once (the core asks a whois); "Notify when Hot List users come online" (hotlist/
  notifyOnline) now works: status bar note and tray notification, not for an entry added a moment ago.
* **Confirmations name the row** [ui-g]: Transfers ▸ Cancel asks `Cancel the download of
  '<file>'?` (several: the list of names) like Delete File; Hotlist ▸ Remove names the user.
* **Speed limits one click away** [bw-1] (owner: "the speed limiter that is configurable for both
  upload and download"): the Bandwidth page has a face-coloured row above the two graphs (3 px below
  the page buttons, 22 px): `Limit download [x] [value] KB/s   Limit upload [x] [value] KB/s`, a grey
  note (`Schedule in force until 18:00: DL ..., UL ...`, `Your limits win until 18:00, then the schedule
  applies again`, `Schedule starts Mon 08:00`, or `LAN peers are not limited`) and a `Settings...` thin
  button (Settings ▸ Bandwidth Throttle). The graphs below keep the classic layout. Each graph draws the
  limit in force as a dashed line (text colour dashes, background colour gaps, so it shows over any
  series) with `Limit 500 KB/s` at its right end; while the traffic stays below a third of the limit the
  axis does not stretch to it and only `Limit ... (far above)` shows at the top. The status bar adds
  `(limit 500 KB/s)` after each rate; the title (and so the tray tool tip) adds ` - DL limit 500 KB/s,
  UL limit 50 KB/s` (` (schedule)` when the schedule sets them) whenever a limit is in force. The tray
  menu has `Speed Limits ▸` after `Color Theme ▸`: `Speed Limits On` (switches both limits off and back
  on, the values and which of the two were on are kept), `Download: <in force> ▸` and `Upload: <in
  force> ▸` (`Unlimited`, four presets from the connection type, 10 / 25 / 50 / 75 % of a typical line,
  plus the last custom value, `Other...` for a typed value), the schedule state and `Resume Schedule`
  while the user's limits win, `Bandwidth Settings...`. Values are KB/s (1024 bytes) everywhere; the
  spin boxes and `Other...` also take `2.5 MB`, `800 KB`, `1 MB/s`. Upload limits are at least 10 KB/s
  (tool tip says why: tit for tat / eD2k credits). Who wins against the schedule: the latest action. A
  limit changed during a schedule window (row, tray, Settings, script) wins until that window ends;
  editing the schedule hands control back to it at once. Settings ▸ Bandwidth Schedule says what is in
  force now and why.
* **Download order and Preview** [dl-1] (owner: qBittorrent's two flags, and "preview a file ...
  let the user choose the player the first time"): the download file-row menu has two checkable entries
  after `Priority ▸`: `Download In Sequential Order` and `Download First And Last Pieces First` (checked =
  every selected unfinished download has it; a click switches it for all of them; greyed for a completed
  download). A download with a flag shows a small mark after its name (`  [Seq]`, `  [F+L]`,
  `  [Seq F+L]`) and the File / Status tool tips say `Download order: in sequential order, first and last
  pieces first. Followed by: BitTorrent, HTTP.` (or that no connected source can follow yet). Defaults for
  new downloads: Settings ▸ File Transfers ▸ Downloads (`Download new files in sequential order`,
  `Download first and last pieces of new files first`, both off); Add Link has the same two check boxes
  (dialog 420 x 236, buttons moved down). The classic incomplete-download block `Open` / `Play` (greyed) /
  `Open Containing Folder` gets `Preview` after `Play` for an audio / video file: `Preview` (single file),
  `Preview...` (a bundle: a chooser `Preview` lists its media files with progress and `Ready` or why not),
  or the reason when the file cannot be played yet (`Preview: needs the beginning of the file`,
  `Preview: needs the end of the file`); clicking that reason switches both flags on for the download (the
  entry is greyed when both are on already). Not offered for other file types or when Settings ▸ File
  Launching ▸ Launch Options ▸ `Allow previewing incomplete files` is off. The first preview asks `Preview
  With`: `The system's default player` / `This program:` [editable list of the players found] [`Browse...`],
  `Remember my choice` (checked); Settings ▸ File Launching ▸ `Preview Player` (new sub page) changes it
  (`Ask the first time` / system / program + path, lists the players found). A completed audio / video
  file adds `Open With Preview Player` after `Open Containing Folder` (Open File keeps the system
  default). Double-click is unchanged (a running download expands / collapses; the original WinMX had no preview on
  double-click, and a modal player question on a double-click would surprise).

* **Verify File and Restart Download** [ver-1] (owner: "reverify the file once download finished or if
  paused, or to restart it from the beginning if user wants. In case of verification, parts/blocks damaged
  have to be redownloaded"): the download file-row menu has `Verify File` and `Restart Download...` right
  after `Pause` / `Resume` (menu only: the two button rows keep the classic layout). Both act on every
  selected download that can; a greyed entry's tool tip says why (`Cannot be verified now: Nothing of it has
  been received yet.`, `... It is being verified now.`). `Verify File` is offered for a finished row, a
  paused, stopped (error, timed out) and a running one (a running download stops fetching for the check and
  goes on by itself): every block on disk is read again and checked against the block hashes the download
  knows (torrent pieces, eD2k parts, tiger tree leaves, the block hashes a file keeps from its final check);
  the row says `Verifying 42%...` (`(1 part damaged so far)`); Pause stops the check. [iss-11] (#37) Files are
  verified a few at a time: at most 2 at once and one per disk (as the checks after an unclean stop); the others
  wait their turn in the order of the list, the row says `Completed, waiting to verify` (an unfinished one
  `Waiting to verify (<its status>)`), `Verify File` is greyed for it (`It waits to be verified: a few files
  are checked at a time.`), Pause ends the wait (as it stops a check), and a wait or a check cut short by
  closing OctoMX goes on after the next start. Damaged blocks, and
  only those, are downloaded again (a finished row becomes unfinished until they are back, its file is not
  shared meanwhile and stays where it was, with its name). The answer is the page's notice and the row's
  status text: `Verified: 'name' is intact.`, `Verified: 2 parts of 'name' (19.5 MB) are damaged; they are
  being downloaded again.` (a paused one: `... when you resume it.`), `Cannot verify 'name': the finished
  file is no longer at <path> ... Restart Download fetches it again.`, `... was changed (it has 1.2 MB, the
  download 1.3 MB) ...`, `'name' cannot be verified: no checksum is known for this file.`, and for damage only
  a whole-file checksum shows: `... the damage cannot be located yet. OctoMX asks the networks for block
  hashes ...`, then either the repair or `'name' is damaged, and no network gave block hashes ... Restart
  Download fetches it again.` (the row `Complete, but damaged: Restart Download fetches it again`, not
  shared). `Restart Download...` is offered for every download and always asks (`Restart Download`, buttons
  `Yes` / `No`, default `No`): `Restart "name" from the beginning?` with one line per download naming what is
  thrown away ([del-611] `the finished file (263 MB) is deleted permanently`, `what was received so far (12.3 MB
  on the disk) is deleted permanently`, a file the download did not create `stays on the disk`). Yes: the same
  row (same id, sources, folder, name, priority, wanted files, order flags, AFS / AEQ) starts from zero, running
  even if it was paused; the notice `'name' starts again from zero: its old data was deleted for good.` Script driver: `verify-file <name part>`, `restart-download <name part> [yes|no]`.
  [iss-5] (#29) A finished torrent whose torrent left the BitTorrent session (Settings, Torrent Seeding,
  "remove" when the seed limit is reached) is verified all the same: with the checksums of the whole file
  when they are known (a single file the library hashed), else the torrent comes back paused from its
  .torrent file for the check and leaves the session again when the file is intact (damage: it stays and
  fetches the damaged pieces). Only with neither is `Verify File` greyed: `The torrent is no longer in the
  BitTorrent session, its .torrent file is not on this computer and no checksum of the whole file is known;
  Restart Download fetches it again.` The reason of a greyed entry shows in the status bar as soon as the
  mouse is on it (a greyed entry is never highlighted, so this does not wait for its tool tip).
* **Pause of a finished torrent** [iss-5] (#31): `Pause` in the download menu also pauses the seeding of a
  finished torrent: no uploads (its upload rows end), no announces (the trackers hear `stopped`), its peers
  are let go; the row says `Complete, paused` at once, and the pause holds over a restart. `Resume` lets it
  seed again. `Pause All` / `Resume All` (menu of the empty list area) include the finished torrents, as
  qBittorrent does. A torrent the seeding limits stopped says `Complete, not seeding: the seed limit was
  reached (Settings, Torrent Seeding)` (or `seeding of finished torrents is off ...`, `no longer
  shared`); there is nothing to pause, and the limits never resume a torrent the user paused. A finished
  eD2k, Gnutella, OctoMX or Soulseek download is offered from Shared Files: Pause is greyed for it and its
  tool tip says so (unsharing the folder in Shared Files stops it).
* **Edit Trackers** [trk-1] (issues #12, #13): `Edit Trackers...` after `Restart Download...` in the download
  file-row menu, for every selected download that is a torrent or has one among its sources (greyed with the reason
  in the tool tip otherwise). One torrent: a list (`Address`, `Tier`, `State`, `Seeds`, `Peers`, `Message`, the
  states go on while the window is open; [i2p-616] a tracker asked again after it failed says `Asking again...` and
  `Last time: <what it or the system said>`, the whole text in the tool tip) with `Add...`, `Change...`, `Remove`, `Tier Up`, `Tier Down`, `Reset` (what
  the link or the .torrent came with). A step up or down leaves a shared tier for one of its own, the next one joins
  the neighbour. Several torrents: `Add`, `Remove` (select what to remove, with the number of torrents that have it),
  `Replace one address`, `Replace the whole list`; a line and a list say what changes for which torrent before `OK`.
  Addresses start with http://, https:// or udp:// and are checked as they are typed; a list has one address per
  line, a blank line starts the next tier. A removed tracker is not added again by OctoMX (extra trackers, searches,
  trackers added to all torrents); after `Replace the whole list` it adds none at all. Kept over a restart, an update
  and Restart Download. A private torrent: a line in the window, and a question (default `Cancel`) before trackers of
  other servers are added. A torrent only over I2P [i2p-1] keeps only trackers inside I2P (`.i2p` addresses): others
  the user adds are not used by it (also not after a restart or a move there); its planned list shows those inside I2P
  and those of `Trackers inside I2P`.
* **Rename** [iss-12] (issue #43): `Rename...` (shortcut `F2`, shown in the menu) after `Change Destination...` in the
  download file-row menu; F2 on the downloads list renames the one selected download. One row only (greyed with
  "Works on one item at a time" for several, greyed with the reason for a download that cannot be renamed now: being
  finished, moved, verified, restarted, streamed, a torrent without its file list or outside the BitTorrent session).
  The `Rename` window (`renameDialog`, fixed 400 x 196 design px, 226 with the choice box): `New name for "<name>":`,
  the name box (`renameEdit`, the name without its extension selected), a hint line (`renameHint`: what is wrong with
  the name, or `Not every system can store this name; it will be: <repaired>`), a note (`renameNote`: what the
  networks keep: the torrent's info-hash and magnet name, or the hashes and the name searches use), `OK` (`renameOk`,
  greyed while the name cannot be used) and `Cancel` (`renameCancel`). The rules (`src/api/mx/file_names.h`) are
  those of Windows on every system: refused are an empty name, `.`, `..` and names with `/` or `\`; repaired are
  `< > : " | ? *` and control characters (to `_`), leading / trailing spaces and trailing dots (removed), the device
  names `CON PRN AUX NUL COM1-9 LPT1-9`, also with `¹ ² ³` (a `_` after the base) and names over 255 characters or
  bytes (cut before the extension). Refused too is a name of the form OctoMX and BitTorrent give their working files
  (ending in `.part`, `.part.met`, `.part.moving`, `.renaming`, `.parts`, `.!mx`; the hint says so), except the item's
  own name (the name it had before a rename, or a torrent file's own name), which can always be given back. On the disk a
  change of case only on a disk that does not tell case apart and a path the system cannot take are refused; a name
  another download in that folder uses now or when it is finished (any network) is refused with a message box.
  Names that differ only in Unicode form (and in case on such a disk) are the same name. A rename never replaces
  what is on the disk, also when it appears in the moment of the rename, and never copies. A torrent is paused
  while its files move (trackers see a stop and a start) and runs on as before (running, queued or paused, also
  after OctoMX was stopped in the middle); a pause, resume, removal or check given meanwhile is done when the rename
  ends, `Change Destination` is refused until then. The names of a torrent's files are decided before it can write
  (a `.torrent` at the add, a magnet link at its metadata, before any download): a file that another torrent
  (open or I2P) has or will write, unless that one is complete and of the same size, or that is another
  download's or a shared library file of another size, gets the free name `<name> (2).<ext>`, and the status
  line says so ("A file of that name in this folder belongs to another download, another torrent or the
  library: this torrent writes "a.bin" as "a (2).bin"."); anything else is as before (a file of its name and
  size on the disk is taken as its data and checked: a torrent added where its data is seeds it). Limits,
  said plainly: a file of the same name and exactly the same size is taken as the torrent's data, checked
  and rewritten where it differs, also when OctoMX knows it as another torrent's complete file or a finished
  download (that one is not checked again; the log names both); a file of the torrent's name that OctoMX
  does not know, of any size, is taken as its data too, rewritten where it differs and cut or extended to
  the torrent's size; files other programs put there later cannot be protected. When the names cannot be
  put in effect (the folder `.<id>.names` beside the files cannot be made: no write access, a file of that
  name in the way) the row downloads nothing and its error text says why ("Cannot prepare the names in
  <folder>: <reason>"); the step runs again after 10 s, 30 s, 90 s and 270 s, at Resume and at the next
  start, and the error goes once it succeeds. Pause and Resume while it waits, and its metadata, are kept
  over a stop of OctoMX. A download that finishes takes the next free name `<name> (1).<ext>` also where a
  torrent will write, and `Change Destination` of a torrent is refused where another download or torrent
  has or will write one of its files. A name that is taken in the folder
  is never overwritten: a question offers the free name
  `<name> (2).<ext>` (`Use "..."`) or `Another Name...` (back to the window). What the disk refuses (the file open in
  a player, a read-only folder or disk) is a message box; nothing is changed then. [hash-614] While OctoMX itself is
  hashing a file under the renamed name, the hashing lets go first (at most 10 s; a torrent's files at most 60 s more)
  and goes on under the new name without reading the file twice; on Windows this was `access denied`. When another
  program has it open the box ends `Close the program that has it open, or try again in a moment.` A torrent's rename ends a moment
  later (the status line says it; a failure is a message box). `Select Files...` gets a `Rename...` button
  (`bundleRename`, after `Select None`) for the selected file; its window has a `Rename:` box (`renameWhat`) with the
  file and each folder it is in. The magnet link copied from a renamed torrent keeps the torrent's own name.
* **Trackers Added To Every Torrent** [iss-4] (Settings, BitTorrent, `Trackers and Peers`, a group under the check boxes):
  `Add these trackers to every torrent` (`bt/autoTrackers`, off) and a box with one tracker per line
  (`bt/autoTrackerList`, empty; a list pasted from a site works: blank lines are skipped, trackers separated by `;` or
  blanks are read, pieces that are no tracker address OctoMX can announce to (udp://, http://, https://; no ws://) are
  ignored), a line under it counts them (`3 trackers, 2 ignored (no tracker address), 1 written twice`); the box is
  written when it loses the focus or the window closes. While it is on, every torrent gets the trackers of the list it
  does not have yet (compared as tracker addresses, `trackerKey`: case of scheme and host, a default port, a last slash),
  in a tier of their own after its own trackers: new ones however they come (magnet link, .torrent file, web search,
  link, a file shared as a torrent), and those in the list when it is turned on, when the list changes, and at every
  start. Never a private torrent (a magnet link gets them only when its metadata shows it is not private, the trackers
  of the link itself stay), never one only over I2P; one also over I2P asks them directly, as its other trackers.
  Taking one out of the list or turning it off leaves them in the torrents (the text says so and names `Edit
  Trackers...`); one removed there for a torrent is not added to it again (kept with the torrent). The proxy and
  anonymous mode apply to them as to every tracker. `Extra trackers for magnet links only` (`bt/extraTrackers`) stays
  as it was: magnet links only, when they are added.
* **[ui-h] No control that does nothing.** Every visible setting either works (proven by a test or
  a reader the settings registry `tests/ui/settings_registry.h` names) or is off the UI; its key stays
  readable (hidden in the schema) so old profiles load. Removed from the original pages, because
  nothing in OctoMX reads them and they have no sensible meaning today:
  - Internet Connection: the `In/Out UDP Packets` page (the OctoMX network uses the TCP port number
    for UDP too, every other network has its own port on its page) and the `Host Name Resolution` page
    (names are looked up by the operating system; the SOCKS5 host name switch stays). Their two jump
    buttons are gone, `Connection Test...` moves up. The Setup Wizard has no UDP page any more.
  - OctoMX Peer Network: `Preferred Peer Cache` and the whole `Primary Connection Advanced Settings` box
    (allocated bandwidth, search thread priority and duty cycle, the slow-CPU switch) and its Reset
    Defaults; a short text says why. `Connect automatically on startup` stays.
  - Other Networks: the default password, the login time out, the connection attempt limit and the raw
    IP import switch (no network logs in with a password). Default Login stays (eD2k nick).
  - File Transfers: five of the nine rows (purge inactive sources, clear incomplete downloads,
    running download, pending / running upload time outs); the check boxes below move up.
    (`Clear incomplete uploads after` was gone too and came back with [ui-k].)
    Queuing: `Max downloads per user`. Bandwidth Throttle: `Throttle Process Interval` (the limiter
    measures time continuously). Miscellaneous: `WinMX Main Thread Priority`.
  - Library: the editable `Available Filetypes` list becomes a read-only list of the type table with a
    `Shared File Types...` button (the dialog where sharing per type is chosen).
  - Appearance: the colours `Already Shared`, `Private Message` and the OpenNap user list colours
    `Server Traffic` / `Other`; the Channel Window page shows the user list colours that are used
    instead (`User Names`, `Admins (@)`, `Voiced (+)`).
  - Pages of our own: connection cap (all networks), eD2k servers from clients, chat on / off, web back-ends and
    local index, logging chat rooms and private messages, Group identical files, Ping results, the
    stall time out, folder per bundle, clear cancelled (a cancelled download is removed at once),
    graph minutes, warn before opening programs (the same as the dangerous file type switches),
    one copy only, prevent sleep, list font size, language code.
* **[ui-h] Made to work instead:** the Incoming Message Alert (Quiet / System Beep / new `Built-in
  Sound` / .wav, plus a `Test` button), `Play sounds`, `Play a sound when a download completes`, a new
  `Play the message alert when a Hotlist user comes online`; the chat warning's `Do not show this
  warning again` box (18 px taller dialog); Groups expanded by default; New downloads expanded (default
  now on, as the page always behaved); Switch to Transfers (downloads from Search / Browse; Add Link and
  pasted links always showed Transfers); the double-click action; the File Launching entries in the
  menu of a complete download (entries with a program; on Windows also a shell verb, never a second
  Open) and the Launch Options programs; Always on top; Flash the taskbar; Show notifications in the
  tray (a master switch for the balloons); the last Settings page; grid lines and the Grid, Selected
  Text and Column Header Text colours; the chat user list background, admin and voiced colours; log
  size and files kept; Rats Search maximum results and bootstrap peers; the Queuing "change reported
  connection speed" (on the OctoMX network, from its running uploads); "Unable to accept incoming
  TCP connections" now also marks the OctoMX network firewalled.
* **[ui-h] Lists:** the chat user list keeps column minimum widths from its content (the Speed column
  never cuts "Unknown"), the list and its splitter keep the width they need; the channel list's Users
  column likewise. **Update boxes** use OctoMX's own information sign on every platform.
* **Same file on several networks, matched by name and size** [merge-1] (owner: "why the files are
  separated? From size+name seems to be the same file", then "apply this file name / size rule to all
  networks if the same hash is not available"): Search shows one row for hits of any networks (torrents
  with one file included) with exactly the same byte size, the same extension and the same name by the
  one rule (`SearchMerger::sameName`, 60 % of the words); the Network column names all of them
  (`BT+eD2k+Kad`), Peers is their sum. The child row of a copy matched only by name and size has
  `same name and size, checked while downloading` at the start of its Status; the parent row's tool tip
  (File, Network, Status) says `Probably the same file on <networks>: same name and exact size, but no
  common hash.` / `Every block is checked while downloading; a network whose copy differs is dropped.`
  No new colour: the text is the mark. A folder torrent that holds such a file is a child row of the
  plain file, `BT (inside "<torrent name>")`, and the folder's own row stays, its tool tip listing
  `Also found elsewhere (same name and size): <path> (<networks>)`. Transfers: such a source says
  `(same name and size, checked while downloading)` after its status until a verified block confirms it,
  then `(confirmed)`; extra rows `The eD2k copy is a different file: dropped (3 sources failed the check,
  1.2 MB fetched from it)` / `The eD2k copy is the same file: confirmed by BitTorrent piece hashes`;
  `Search by name and size` says how often it searched, when it searches again and which hashes check
  the blocks, followed by one row per network (`By name and size: eD2k`: `2 copies with the same size
  and name, 1 delivering`, `none (searched twice)`, `Skipped: not connected`); a network asked for
  sources that has none says `Asked, nobody has this file yet (asking again in 9 min)` instead of an
  endless `Waiting for Network Reply...`. A completed file whose other copy disagreed at the end says
  `Complete, but the eD2k copy was not the same file (its eD2k hash differs; this file is complete by
  BitTorrent piece hashes)`. With the setting `search/mergeByNameAndSize` off (default on), only plain
  files with equal normalised names merge (a bundle never meets a non-bundle).
* **More of a torrent one file of which is here** [bundle-1] (owner, 6.01: one file of a folder torrent had
  been downloaded through its `BT (inside "...")` source; asking for the whole torrent later put a row on
  `Complete` at once with nothing downloaded and empty files). A request that asks for files of a torrent
  that a download of the list already has in BitTorrent (a whole torrent, files chosen in Select Files, or
  a plain file whose `BT (inside "...")` source is that torrent) **widens that download**: one row for the
  torrent, it wants the union of the files, its name and size become the torrent's (a row of one file
  becomes the torrent's row, `Select Files...` then applies), a finished one goes back to downloading,
  the files it has stay and are not fetched again (libtorrent checks them by their pieces; they stay
  shared while the rest comes), the other networks' sources of the first file keep serving that file.
  [mine-614] A .torrent (or its link) opened for a torrent that has a row: `Select Files` shows the row's present choice
  (not every file ticked), marks the wanted files that are complete `here already`, and says under the totals
  `This torrent is in the list already: your choice changes its download.` (`bundleInList`); OK without a change
  changes nothing. A torrent that seeds without its row and is asked for again with its files kept wanted (the local
  API, the file choice off, one file from a search) downloads the new files; since 6.11 it was paused for good.
  A request that asks for nothing new is `here already` (a finished row) or joins the running one. A row the
  user paused stays paused: the status bar says `"<file>" is now part of the download of "<torrent>", which
  is paused: resume it to download.` (the torrent itself asked for: `"<torrent>" is in the list already and
  paused: resume it to download.`); nothing is fetched from any network until Resume. Files
  that are not wanted are never created; a file unticked in Select Files that holds no byte yet and that
  this session made (a widening or Select Files wanted it while it was not on the disk) is removed from the
  disk with the folders made for it that are empty, the edges of its pieces stay in the torrent's part
  file; a file with any byte, and a file of the user's (a torrent seeded in place), stays. **A file of a
  torrent that is not complete is never listed, hashed or offered** [hot-603b] (owner, 6.02: the fragments
  of the files unticked while a season torrent ran were white in Shared Files, hashed and offered to every
  network as complete files): complete is the torrent's own count (every piece of it checked), not the
  size on the disk (an unticked file may have its whole length with holes in it). It holds in every state
  of the row (downloading, finished, paused, stopped by its seed limit, out of the session) and also in
  the moments after a start before the torrent's state is known (then every file the row does not want
  is held back); an unwanted file that is complete (all its pieces came with its neighbours) may be
  shared. A row that leaves the list (Clear, Remove keeping the files, cleared by itself) leaves its
  incomplete files withheld: stored in the profile (`withheld-files.json`), never offered while they stay
  as they were; a file that changes (same path, other size or time: completed again by a download or by
  the user) or goes is forgotten and is the library's again. Fragments that 6.02 offered already are
  taken back from every network at the first start (as a file that becomes busy); fragments of rows
  that 6.02 cleared cannot be told from the user's files and stay shared. An empty file (0 bytes) is
  never shared. While a
  widened row downloads, its Network column names a network of another file's copy only while that file is
  wanted and missing (a complete first file's eD2k copy is not named). Select Files with every file ticked
  wants every file (before 6.01 it wanted none and the row stayed `Complete`); with no file ticked its OK
  is disabled (an empty choice means every file; to download nothing, pause or remove the row). A row that was cleared or removed is not widened: the request
  is a new download that checks what is on the disk. Not for a download in I2P only, while it is moved,
  renamed, verified or still waiting for its metadata (then the old way: a new row or the join).
  **Other Files Of This Torrent...** [parent-files] (owner, 6.10: "If it's a torrent (any type) should work
  always. If you don't have the torrent, when clicked you should retrieve it"). On every Search row and
  source row that is or comes from a torrent, whatever the network: a BitTorrent source (also the BT
  source row of a mixed result, and the collapsed mixed row), a web index, Rats, the OctoMX network or
  any source that names a v1 or v2 info hash, a magnet link or a `.torrent` address, a file whose own
  hashes name a torrent, a `BT (inside "...")` source. On the torrent's own row it says **Files Of This
  Torrent...**. Greyed, with the tool tip `The torrent "<name>" holds this one file only: it has no other
  files.`, when the list is known and holds that one file. A row whose sources name several torrents has
  the sub menu **Other Files Of This Torrent** with one entry per torrent, `<name> (<size>, <n> files)`
  (size and count as far as known). One row at a time. In Transfers: on a download (and on the BT source
  row of a download) whose file is one of a torrent, or whose file has a torrent's info hash; not on
  uploads or on the torrent's own row (Select Files is there).
  It opens `Select Files To Download` **at once**. While the list is not known the window says `Fetching
  the file list of the torrent "<name>"...`, `Fetching the file list... (<n> s)` and `Asked now:` with one
  line per source, in this order from the cheapest: what is known (the searches, their cache, a
  download in the list, a list fetched before: no wait at all), the `.torrent` file of a web index
  (`The .torrent file at <host>`), `Rats users who know this torrent`, and after 3 s (at once when none of
  these is there or the `.torrent` failed) `The BitTorrent swarm: DHT, trackers and peers (this can take a
  minute or two)`. The first list whose info hash is the torrent's wins; a list of another torrent is
  dropped. The list, OK, Select All, Select None and the filter are off while it fetches (an empty choice is
  never taken for "every file"). The list fills in when it arrives (10,000 files within a second); the
  clicked file is ticked, found by its file index, else by its size and name; when it is not in the list
  nothing is ticked and the window says `The file you chose is not in this list, so nothing is ticked.`
  When nothing answers: `The file list could not be fetched.` with the reason in plain words (`No peer of
  the swarm sent the file list within 120 s.`, `BitTorrent is switched off, so the swarm is not asked.`,
  `Nobody answered in time.`, ...) and **Try Again**. Cancel (or closing the window) stops the fetch.
  OK asks for the ticked files (Search: the torrent with them, with the other networks' sources of the
  clicked file for that file; a download of that torrent in the list is widened as above; Transfers: the
  row wants them, or the torrent is asked for with them).
  **The swarm fetch**: the torrent is added to the BitTorrent session for its metadata only (no file is
  wanted, upload mode, never in Transfers, never saved, nothing created on the disk), and removed as soon
  as the metadata is there or after 120 s; at most 3 at once (the others wait), the trackers and peers of
  the links go along. The metadata is kept for an hour (16 torrents), so a download that follows starts
  with it. The rules of the network hold: the proxy and the adapter as for any torrent; with "Only over
  I2P" for new torrents it runs in the I2P session and no `.torrent` is fetched from the web; with
  BitTorrent off the swarm is not asked and the window says so. Why 120 s: the metadata of a torrent with
  live peers arrives in a few seconds; DHT lookups for a rare torrent take up to a minute; past two
  minutes an answer is rare and the window should end.
  **Tool tips**: the Search row (File, Network, Status) and the Transfers row (File,
  Status) have the line `Part of the torrent: <name>, <n> files, <size>`. **Mark**: the Network column
  of the collapsed Search row says `BT (in torrent)` instead of `BT` when its only BitTorrent source is
  a larger torrent that holds it (`BT (in torrent)+eD2k`); no new column, no colour. A list that a fetch
  learns teaches the rows of the open searches the same way (the mark and the tool tip follow).
* **The files of a torrent are chosen before its data** [ask-files] (owner, 6.10: "when a torrent is a
  multi-file ... you should ask the user to choose the files to download ... Otherwise the user starts a 100GB
  transfer without knowing what's inside"). A torrent that the user starts in the window (Download or a double
  click in Search, Add Link..., a magnet or .torrent from the system, a second instance or the command line, a
  pasted or dropped link) and whose files are not chosen yet (not the window of Search, not Other Files Of This
  Torrent..., not one file inside a torrent) first fetches only its file list. Its row is in Transfers at once:
  `Fetching its file list from 3 peers`, `Fetching its file list: looking for peers (DHT, trackers)`, after the
  metadata timeout `Fetching its file list: no peer has sent it yet, still asking` (no time limit removes it).
  While the list is fetched nothing of the torrent's data is asked for (libtorrent wants no file of it from the
  add on, `{-1}`), the other networks' sources, the search by hash and the search by name and size wait. A list
  of one file (pad files do not count) downloads at once. A list of several files: the row waits (`Waiting:
  choose its files`, state Queued; nothing downloaded, no file or folder made, no place in the queue, not counted
  as a running download by the exit question), its torrent is paused, and `Select Files To Download` opens by
  itself with every file ticked. OK starts the ticked files (every file ticked: every file); Cancel or closing
  the window leaves the row waiting; a double click on it or `Select Files...` opens the window again; Remove is
  the way to say no. Pause and Resume keep it waiting; a row chosen while paused stays paused. After a restart or
  a crash it still waits (the engine state `askFiles`; the BitTorrent session keeps the empty wish, also before
  the names of its files were decided), the window does not open again by itself. The window is never in the
  way: not modal; several torrents open one after the other in the order their lists came; it never takes the
  keyboard focus from another program, nor from a text field of OctoMX the user types in (shown without being
  made active; a click into it makes it active); while the main window is minimised or in the tray nothing
  opens: the tray message `Choose the files to download` (`<torrent>: its list of files is here. The window
  opens when you come back to OctoMX.`) says it, the window opens when the main window comes back or the message
  is clicked. The window has the tick box `Ask this for every torrent of several files`, the setting
  `transfers/askTorrentFiles` (default on; Settings ▸ File Transfers ▸ Downloads `Ask which files of a torrent
  of several files to download`). Off: as before 6.10. A request for the whole torrent while a download of it
  wants some of its files (Search, Download on the torrent's row) asks first too: the window opens with the
  files it would want ticked, and nothing is added before OK; a request for a torrent whose row waits opens
  that row's window. Not asked: rows restored at a start, a torrent the engine promotes or adds itself, a
  stream, and the local API (docs/API.md), which keeps its behaviour.
  **The window** `Select Files To Download` (560 x 450 at 100 %): the files in their folders (the folder every
  file is in, the torrent's own, is not a row; a folder ticks and unticks its files and shows partly ticked;
  large lists open with their folders closed), `Filter by name` (shows the files whose path contains the
  text; Select All and Select None act on the files shown), a click on `File` or `Bytes` sorts (sizes start
  with the largest; a second click reverses), the line `2 of 3 files selected, 4.29 MB; 120 GB free on the
  target disk` (`; only 3.1 GB free on the target disk` when the ticked files do not fit), files that are
  here already (italic, ticked, their bytes not counted: `... to download (8.79 KB here already)`), a free
  line under it for the callers' tick boxes, OK disabled while nothing is ticked. 20,000 files open in about
  0.1 s.
* **A new torrent meets a file in its folder** [ask-612] (owner, 6.12: no silent overwrite, no "replace").
  When the names of a new torrent's wanted files are known (at the add for a .torrent, when the metadata comes
  for a magnet or a Kad/eD2k download that becomes a torrent) its folder is looked at off the main thread; until
  then libtorrent wants no file of it and nothing is written, cut or renamed. Files there that are not this
  torrent's own (files OctoMX made for it: removed and kept, Load Incomplete, a seed without its row, a restart,
  Restart Download, more files ticked later; they are taken up as before) make the row wait: `Waiting: a file of
  this name is in its folder` (state Queued, its torrent paused, after a restart still waiting; the question does
  not open again by itself). The question `File Already There` names the file (or how many and the first five)
  and the folder, says whether the size is the same, and offers `Save under a new name` (the default: beside
  it as `Name (2).ext`, a torrent of several files in `Folder (2)`), `Use my file` (checked, its good parts kept,
  the rest downloaded into it; it is changed if it is not the same; noted as there before the download, so a
  delete keeps it) and `Cancel` (the row goes, the files stay). The folder is looked at again right before the
  answer is applied. A double click on the row or `Files Already There...` in its menu opens it again. Not
  modal, one at a time, nothing opens while the window is minimised or in the tray. An unticked file in the way
  is never written into: it gets a free name at once. Under "Only over I2P" a file in the way stops the download
  as data that was not fetched over I2P does. The local API (`ifExists`, docs/API.md) and links of the command
  line or the system never ask: new names.
* **Downloading a file that is here already** [ask-612]. A start in the window (Download in Search, Add
  Link..., a link) of a file whose hash is that of a file of the library or of a finished download that is still
  on the disk asks first: `You already have this file. Download it again?` with its place; `Download again`,
  `Open folder` (the question stays), `Cancel` (the default). Several at once: one question. The disk is looked
  at off the main thread. The same name and size without a common hash is not the same file. A finished torrent
  of the list is there once and is not downloaded again (the question says so, without `Download again`).
* **What a torrent of several files leaves on the disk, and more of its files later** [after-files] (owner,
  6.02: a season torrent, all files but two unticked while it ran; after it completed the folder held the
  two files, a 5.56 MB piece of a video, small subtitle files and every other file at 0 bytes, all of them
  in Shared Files, and there was no way to get more of its files). Since 6.10:
  **The disk.** When the row completes, the files of its torrent that it does not want and that are not
  complete are deleted for good (not to the trash: a fragment is worth nothing), with the folders of the
  torrent that are empty then; the pieces they share with the wanted files stay in the torrent's part file,
  so the wanted files stay complete, seeded and whole after a recheck and after a start. A file is deleted
  only when (a) this download made it (the record taken when the torrent's metadata came: which of its files
  were on the disk before; not the name), (b) it is not complete by the torrent's own count, (c) its size and
  time are still what OctoMX last saw written (stored with the row before the delete; a later start deletes
  only a file that is still so), (d) no other download claims it and the library does not list it, (e) no
  link or junction on the way below the save folder, and it is strictly below that folder, a plain file, not
  larger than the torrent's file. Anything not known: it stays, withheld from sharing as above. Rows of 6.02
  recorded no size and time: what they left stays (withheld, not deleted). A complete file that is not
  wanted is never deleted unless the user asks in Select Files (below). The deletes run on the engine's
  disposer, off the window's thread; the log says what went and what stays and why.
  **[after2] What it holds decides** (reviewer, 6.10: a user's own copy of an unticked file, put there while the
  torrent ran, was taken "as it is"): on top of the rules above a file goes only when this download ever gave it a
  priority above 0 (stored with the row before libtorrent could write; rows of older versions: nothing goes) and
  when its content is the torrent's: every piece the torrent has that touches it is on the disk as the torrent
  verified it (the v1 hash of a piece inside the file, the verified bytes of a piece across its edge), every other
  byte is zero, at least one piece verified; a 0 byte file goes when the torrent's file is larger, it was wanted and
  it is still empty. Read and deleted through one descriptor (Linux, macOS: a folder descriptor walked down from the
  save folder without following a link, the last look on the same descriptor, exactly one hard link, no extended
  attributes beside the system's labels, the same device, inode, size and times as when libtorrent closed it, at
  least 2 s later, Linux: not open in another program); Windows: one handle opened alone with delete access (its
  own file, proven_remove_win.cpp). A read error, a short read, a stop, a v2-only torrent, a piece that libtorrent
  wrote only in part (data where the torrent has no piece): the file stays, withheld from sharing. The complete
  files of the tick box: the same content check, of the torrent's size and as the window showed them.
  **While it downloads** [frag-611] (owner, 6.10: "I deselected all but one files. Files already allocated
  remained"): a file unticked in Select Files goes a few seconds after OK, by the same rules, not only when the row
  completes. The torrent is out of its session for a moment (its row shows what it had), comes back without the
  pieces of that file, and the pieces the file shares with wanted files are kept; at most once in 30 s per torrent.
  When the row completes instead: private torrents, v2 only, and while it is checked, moved, renamed or played.
  Ticked again in that moment: it is downloaded again. What cannot be proven the torrent's own stays, as above.
  **Select Files... on a completed row** (Transfers, the row's menu): the window shows the files the row
  wants ticked, the complete ones among them marked (italic, `here already, complete`, not counted in what
  will be downloaded); Select All / Select None; OK downloads what was added (the row goes back to
  downloading; the files that are here are not fetched again). Also after a start of the program. Under the
  totals, while complete files are unticked: `<n> unticked file(s) complete (<size>): delete them from the
  disk`, not ticked by default (they stay on the disk and shared); ticked, OK deletes them by the rules
  above (a complete file of the user's, of a torrent seeded in place or not made by this download stays).
  Double click on a completed row keeps its meaning (opens the file).
  **Shared Files: Other Files Of This Torrent...** (one row; a file or folder of a torrent of several files
  that came through OctoMX): its row in Transfers: the same window as Select Files there; its row cleared:
  the torrent's file list as stored when the row completed or left the list (`torrent-origins.json` in the
  profile: info hash, name, folder, files, a magnet link; the newest 300), the files of it the library lists
  ticked and marked; OK downloads the ticked files that are not here into the same folder (a new row of the
  torrent wanting them; what is here is checked, not fetched). A file of no such torrent has no entry. A
  torrent that 6.02 completed and cleared has no stored list: the entry is not shown for its files.
* **The name OctoMX** [ren-1] (owner: "as a name I choose OctoMX"; "OctoMX is the only version and
  name we use"): every place where the program names itself says OctoMX (title `OctoMX v6.00`,
  `About OctoMX...`, `Exit OctoMX`, message box titles, the `OctoMX Peer Network` tabs and pages, the
  network name `OctoMX` in the Network columns, the default room `OctoMX Lobby`). Where it describes
  itself it says that its interface is in the style of the classic WinMX, with the statement that it
  is independent and not affiliated; it never names an earlier name or talks about earlier versions.
  Labels, menu names and column titles of the original stay as they are; longer texts that were
  taken word for word from WinMX 3.53 (the chat warning, the close prompt, the dangerous-file
  warnings, the connection type explanations, the restart notes and port explanations of the
  Settings pages, the Bandwidth Throttle and File Launching notes, the folder dialog caption, the
  Connection Status texts, the demo chat room) are said in our own words with the same meaning. The
  **About box** is 520 x 346: "OctoMX: file sharing with the classic WinMX-style interface on modern
  peer-to-peer networks.", the networks, and the statement that OctoMX is independent of the
  original WinMX. The first start after an update shows `Updated to OctoMX <v> (from <old>).` with
  the plain version numbers, also after an update from a copy installed before 5.0.
* **Version 6.00 and how versions are shown** [ver-1] (owner: "the version becomes 6.00 everywhere"):
  the project is 6.0.0 and is shown as `6.00`: major, a point, the minor with at least two digits
  (6.1.0 is `6.01`, 6.12.0 is `6.12`, a patch release 6.0.1 is `6.00.1` where the patch is shown;
  5.x versions keep the names they had: `5.15`, `5.9`). The title bar (`OctoMX v6.00 ...`), the About
  box, the setup wizard (`v6.00`), the update boxes ("OctoMX 6.00 is available (you have 5.15).",
  "Updated to OctoMX 6.00 (from 5.15)."), the problem report title and the version the program sends
  to the networks all use it. CMakeLists.txt computes it once (MX_VERSION_STRING); displayVersion()
  shows any other version the same way; versions are always compared as numbers (5.15 < 6.00 < 6.01 <
  6.10, and 6.0 is 6.00, so a skipped 6.0.0 is never offered again as 6.00).
* **The download bar is a map of the file** [ui-i] (owner: "the download bar, in the same style, instead of
  being incremental, shows the parts downloading/downloaded. Of course the bar should occupy the 100% of the
  column width"). The classic progress cell (6-px block, 2-px gap, a bar from row top + 2 to the row bottom
  with a 1-px outline in `colors/progressBar`) now runs from the cell's left edge to its right text margin
  (2 px), in both lists, at every interface scale, following the column when it is resized. On a download
  row the bar shows the file from its first byte (left) to its last byte (right, a bundle: its wanted files
  laid end to end), one flat colour per pixel column: verified parts `colors/progressBar` (`#0080FF`;
  light theme `#0050B0`), parts arriving right now (requested from a source and being received, never merely
  planned) the new colour `colors/progressActive` (`#00FF00`, the transferring green of the original WinMX;
  light theme `#2EA02E`; Settings ▸ Appearance ▸ Transfers Window ▸ `Parts Arriving Now`, which made that page
  two columns, so `Finding Sources / Connecting` is now `Finding / Connecting`), missing parts the bar
  background, and a column whose cells are only partly verified one of 7 flat tones by its verified share
  [bar-1] (1 to 14 % the first, ... 86 to 99 % the seventh; the tones cut the mix of the background and the
  bar colour at 1/8 ... 7/8 of the way a person sees, CIELAB distance, in the user's own colours too: dark
  `#000F1D #001B36 #002A53 #003A73 #004A94 #005BB6 #006DDA`, light `#DDE8F4 #BBD0EA #9ABAE0 #79A3D6
  #598DCB #3977C2 #1C63B9`; before bar-1 one tone, a third of the way, for every share, so a torrent,
  whose parts come from all over the file, looked the same at 10 % and at 80 %): never drawn full while a
  byte is missing, never empty while a byte is there. A column that touches a cell in progress is drawn green, so a
  single part in progress stays visible at any width. The percentage (or, for a paused, queued, waiting or
  checked download that has data, its status text in its state colour) stays centred in the bar.
  [next-small] The whole text is ONE colour (the percentage in the list's text colour, colors/listText: white in
  Classic and Modern Dark, the dark text in the light themes, in every bar, empty and plain ones too; a status in
  its state colour) with an outline 1 px wide at 100 % (as the chrome lines: 2 px at 200 %) in the bar's
  background colour, or black or white where the background reads at less than 4.5:1 on the text.
  Over an empty bar the outline is not seen; over any part, or many
  narrow ones, it stays the same text (owner, after 6.11: the percentage was "impossible to read" when
  every pixel of a digit took a colour from the part under it, several colours per digit over a sparse
  torrent). The look never changes with what lies under the text, so it cannot flicker while a download
  runs; over the verified part the classic bar inverted the text (background colour on the bar colour), now
  it keeps its colour inside its outline. At 100 % the outline reaches the bar's top and bottom rows and
  covers the progress line under the text. Checked in tst_piece_bar pixel by pixel over bars striped with
  every kind of part, in the four built-in themes, at 100, 125, 150 and 200 % and on a Retina-like device:
  nothing of the bar shows beside the text's fill, and the fill reads on the outline at 4.5:1 or more for
  every text colour of the themes and the user's own.
  [bar-1] Under the map, a progress line as in eMule's bar (owner: "it's not clear from the bar that we're
  at 41 %"): 2 design px high along the bottom of the bar, one chrome line of the background above it, the
  bar colour from the left edge to the percentage, the background after it: the whole download at one
  look, the map above it says which parts. Along the bottom because the centred percentage does not reach
  it at 125 and 150 % (along the top the digits reached into it at every scale); at 100 % the bar's inside
  is 10 px and the digits 8, so their last row lies on the line's first, in the colour that reads there. No
  line where the bar has no map (it fills from the left already) or at 100 %; at 1 % at least one pixel,
  at 99 % one pixel short of the end. The status tool tip of such a row has one more line: `The line along
  the bottom is the whole download; above it, the full colour is complete, fainter shades are partly
  complete, green is arriving now and the background is missing.`
  Deviations from the classic look, and why: the bar is no longer 68 px but the column's width; it shows
  where the data is instead of how much; one more colour (green) for "arriving now" and one derived tone for
  "partly there" (one tone, not a gradient: every column stays one flat colour, so the text kept whole
  strokes; filling partial columns from the bottom was tried and drawn as a wave that broke the
  digits). Rows without a map keep the incremental fill: uploads, and downloads whose size or metadata is
  not known yet. A paused, queued, waiting or checked download that has data shows its bar with the status
  text inside (classic: text only); errors keep their red text running over the empty cells, finished rows
  say `Complete`. The status tool tip starts with `412 MB of 1.09 GB (38 %), 6 parts downloading`
  (parts = runs of cells in progress). The core reports the map in `TransferInfo::pieceMap` / `pieceFill`
  (512 cells: state and verified share per cell).
* **Removing a download asks what happens to its file** [ui-j] (owner: "when you delete a transfer
  (completed or not) to keep the file (complete or partial) or to delete both, row and file"). Every way
  a download leaves the list (row D `Cancel` / `Clear`, the file-row menu `Cancel` / `Clear` /
  `Delete File...`, Del, a multi-selection: one question for all) shows one classic question,
  `Remove Download` / `Remove Downloads`: it names the file (or `these 5 downloads`, the first six by name,
  `and 3 more`), says what is on the disk (`The download is finished. The file (263 MB) is in ...`,
  `The download is not finished: 120 of 263 MB are on the disk, in ...`, `On the disk: 1.5 GB in 2 finished
  files and the partial data of 3 downloads.`), what keeping does and, in bold, what deleting does
  (`moved to the trash` / `Recycle Bin`, `where you can restore it`, or `deleted for good. It is on a drive
  without a Recycle Bin and cannot be restored.` with the warning icon), with the buttons
  `Remove from the list, keep the file` / `Remove from the list and delete the file` / `Cancel`
  (plural `files` for several) and `Do not ask again`. Cancel is the default button (Enter and Esc
  change nothing); the delete button is off when nothing is on the disk. Settings ▸ File Transfers
  `Removing a download: [Ask what to do with the file | Keep the file | Delete the file too]` is the
  remembered choice; `Delete File...` asks every time, and a delete that would be for good (no trash) or
  that would delete a file the user chose for Manually Resume / Load Incomplete is always asked. Keep:
  a finished file stays; partial data stays where it is and OctoMX remembers the download
  (`<profile>/kept-downloads.json`): Load Incomplete lists it by its name (`Removed download, 120 of
  263 MB kept`) with its link, the Search mark `Matches incomplete local file` (yellow) shows it, and
  downloading the same file again (or Resume in Load Incomplete) brings the download back with what it
  had (part files: the range map; torrents: libtorrent checks the data it finds). Delete: only what the
  download created goes (the finished file, or the part file / the torrent's files and libtorrent's
  `.parts` file, the folder of a folder torrent as one item when the download created it and nothing
  else is in it, else its files and the folders they leave empty), with its resume data and its record
  in the profile; files that were there before the download, a row that only points to a library file
  (`Complete (already in your library)`) and a finished file whose size changed since are never deleted
  (the question names them). [del-1] What goes is decided when the files are free (a torrent: once it has left
  libtorrent's session, so a file libtorrent made after the click goes too; when that takes more than 10 s, what is
  there goes then and the files are looked at once more when it has), not at the click, and the files go on a thread
  of their own (one delete after the other; the folder the download made goes as one item): the row leaves the list
  at once, the window is never held, and until the files are gone the library
  neither hashes nor offers them. A delete not finished when OctoMX closes (`<profile>/pending-deletes.json`) is
  finished at the next start. [del2] When in doubt, the file stays: a delete whose list holds a path that is empty,
  absolute or outside the download's folder deletes nothing; it never takes a folder at a file's path, a file below
  a symbolic link or junction, nor a file another download claims; once it has looked at the files it takes each only
  while it is exactly as it was then (size and time), also on the retry and at the next start; a second look (after
  the fallback) and the next start without such a look take only files not modified after the torrent left or the
  delete was written down (5 s allowance); the next start finishes only deletes written on this computer within 7
  days. The classic `Confirm File Delete` (`Are you sure you want to send ... to
  the Recycle Bin?` `Yes` / `No`) and the setting `Confirm cancel` are gone: this question replaces both.
  `Clear Complete` (and the automatic clearing of finished downloads) keeps its classic meaning: it tidies
  the list and never deletes a file; since 6.12 the button asks first (below); the upload buttons never touch
  the shared files. Del on the download list is `Clear` (it was `Cancel`, which ignored finished rows).
* **Transfers ▸ Clear Complete asks first** [clear-612] (#62: a click by accident took 150 finished torrents
  off the list, with no way to bring them back at once; the owner: "this should have a confirmation anyway").
  When at least one finished download (complete, seeding or cancelled, also those the filter hides: as the
  engine counts them) would leave the list, the question `Clear Complete` comes first: `Remove the finished
  download from the list?` / `Remove the <n> finished downloads from the list?`, `Its files stay on the disk:
  nothing is deleted.` / `Their files stay ...`, and with torrents among them `It is a torrent: it goes on
  seeding while its files are shared, and it is in the list again when you add it again.` (`One of them is a
  torrent: ...`, `<n> of them are torrents: each goes on seeding ...`). Since 6.13 [mine-612] only the torrents
  that will seed without their row are counted there; those that have stopped (seed limit, paused, or seeding
  of finished downloads off) get a paragraph of their own below it: `It is a torrent that has stopped seeding
  (seed limit, paused or seeding off): it stays stopped, and it is in the list again when you add it again.`
  (`One of them is a torrent that has stopped seeding ...`, `<n> of them are torrents that have stopped
  seeding ...: they stay stopped, and each is in the list again ...`). Buttons `Clear` / `Cancel` (the
  default button; Enter and Esc cancel), no "do not ask again" and no setting; a classic message box as the
  remove question. With no finished download the button clears the finished uploads as before, without a
  question. The button keeps its place and name; its tip ends `(nothing is deleted; you are asked first)`.
  Only the button reaches it in the window (no menu entry, shortcut or tray entry clears the finished
  downloads); the automatic clearing (Settings), the local API (`DELETE /api/v1/downloads?state=completed`)
  and the script driver's `click dlClearComplete` (it meets the question as a user does) are unchanged
  otherwise: the API never asks. The uploads' `Clear Complete` / `Clear Incomplete` stay without a question:
  they take only history rows of uploads, and nothing they take stops a transfer or seeding.
* **Shared Files ▸ Delete File... / Delete Folder...** [ui-j] (owner: "in shared files, give the
  possibility to delete a file or folder"; not in 3.53, which could only unshare). In the menu of a file
  row (`Delete File...`, or `Delete 3 Items...` for a selection), of a folder row (`Delete Folder...`)
  and with Del. The question (`Delete File` / `Delete Folder` / `Delete Shared Folder` / `Delete Files`)
  names the file, or the folder with its number of files and their size, says `It leaves OctoMX's shared
  files and the disk` and whether it goes to the trash / Recycle Bin or is deleted for good; for a shared
  folder (one added with Share Folder) the path is in bold, `Deleting it removes the share AND deletes
  its content (...) from the disk`, and `To stop sharing it without deleting anything, use Unshare
  Folder instead.` Buttons `Delete File` / `Delete Folder` / `Delete 3 Items` and `Cancel` (the default).
  Refused with the reason (nothing deleted, no question): anything outside the shared folders or reached
  through a link that leads out of them; the incoming folder itself or a folder that holds it; the folder
  of unfinished downloads, anything in it or holding it; the profile and the program folder likewise; the
  data of a download still in the Transfers list (unfinished, or a seeding torrent: `Remove that download
  there first: it can delete its file too.`); a file being uploaded right now (`... is being sent to
  <user> right now. Cancel that upload on the Transfers page, or wait until it has finished`: refused,
  never cut off). The library forgets the deleted files at once (the page, what others browse and find).
* **[del-611] Deleting is permanent, file by file** (owner, 6.11: "not use anymore recycle bin. Direct
  deletion"). Nothing goes to the trash or Recycle Bin any more, on any system, in Transfers, Shared Files,
  Restart Download and the local API (`?files=trash` answers `400 trash_gone` and changes nothing). The
  questions say it before anything happens: Remove Download `The download is finished: 3 files taking 700 MB
  on the disk, in ...` / `The download is not finished: 1 file taking 120 MB on the disk, in ...` (what the
  files take on the disk, a sparse file only what was written), in bold `Delete the file: its 3 files (700 MB)
  are deleted permanently and cannot be brought back.`, several `Delete the files: 5 files taking 500 MB are
  deleted permanently and cannot be brought back.`; Cancel stays the default button, and a delete is never
  done without the question (a remembered `Delete the file too` still asks). A torrent's folder is never
  taken as one item: its files go one by one, each only while it is as it was looked at, then the folders
  the download made, deepest first, each only when it is empty; a file the user put there stays, and so
  does its folder. A file another program holds open (Windows) is tried again after 2, 4, 8, 15, 30 s and
  then each minute to about 4 minutes, the other files go at once, the box comes only when OctoMX has given
  up, and until it has gone the file is neither hashed nor offered (also after a restart, when OctoMX tries
  once more). On Windows a read-only file stays and is named; on Linux and macOS it goes as with `rm -f`.
  Shared Files `Delete Folder...` deletes the files of the folder that the list shows (not hidden ones, not
  ones not read yet, not ones the filter leaves out), never through a link, a junction or a mount below it
  (what is behind one stays, with the link), then the folders that held one of them when they are empty
  (an empty folder the user made stays); the question says how
  many files go and what they take and, when there are others, `2 other files in it that the list does not
  show (hidden, not read yet or left out by the filter) stay on the disk, and so does the folder.` A 6.10
  delete still waiting for the trash at the first start of 6.11 is not done: its files stay, are not shared
  when they were not complete, and a box names the folder (`OctoMX did not delete these files:` the folder,
  then `An earlier version was to move them to the Recycle Bin or trash, which OctoMX no longer uses. ...`).
  A delete left for the next start is carried out only on the drive it was asked for and only on files it
  can tell apart from any other (their identity); else the files stay, are not shared when not complete,
  and the same box says so (`They were to be deleted after OctoMX was closed, but it is not certain any
  more that they are the same files. ...`). Files left alone on purpose come in that box of their own
  (`downloadFilesLeft`), never in the box of files that could not be deleted.
* **Search** [ui-j]: the results filter hides a merged row that has an excluded word even when one of its
  source rows does not (so `-eD2k -Kad` or `-debian` alone filter; before, a source row without the word
  kept its parent on the list). Source rows of eD2k / Kad say `4 sources (2 complete)`, never `seeds` and
  `peers` (BitTorrent rows keep `2 seeds, 2 peers`).
* **[set-1] Every setting checked by its effect** (docs/status/set-1.md has the key-by-key table). Changes a
  user sees:
  * Appearance: the three `Ping` colours of the Search Window page colour the Connection Test results:
    they moved to the Main Window page as `Connection Test: OK / Warning / Problem`; `Network Name` moved
    from the Search Window page to the Transfers Window page, where it is used (the network a source row names).
    Lines already in a chat room, a message window or Server Messages take a changed colour at once.
  * Networks page, Connection Type: the texts say what the choice changes (the status line and the Host
    button); the OctoMX Peer Network has no primary / secondary roles. Peer Network Options:
    `Primary connection (full status, host chat rooms)`.
  * Upload Queue: `Only upload to users on my Hotlist (OctoMX Peer Network)`; Downloads: the `Look for
    sources every` row is gone (Auto Find Sources on the Search page sets it, nothing else read it).
  * Every setting that waits for the next start says `Takes effect after a restart.` in its tool tip, the
    language file too (windows opened later use it at once).
  * The Setup Wizard's network and association boxes show the current settings (they were always ticked);
    a mixed set of associations shows partly checked and is left as it is.
  * The Browse window asks before downloading a program, script or archive, like Search (one list of
    risky types for Search, Browse and opening a file).
* **Transfers** [ui-k]:
  * A click on a header sorts the download and the upload list by that column, by value (size, rate and time
    left as numbers, Status: complete, running by progress, waiting, paused, failed); a second click turns it
    round, a third takes the arrow away: the order in which the transfers were added. Rows with nothing in
    the column are last both ways. Sources stay under their download, in the core's order. The choice is
    remembered. Running transfers keep the list sorted (rows move at most once a second); while a button is
    pressed, a menu is open or the mouse is over the rows nothing moves below it (a mouse that has not moved
    for 30 s does not count), selection, open rows and the scroll position stay.
  * Settings, File Transfers: `Clear incomplete uploads after [300] seconds` (`transfers/clearIncompleteUploads`,
    ticked by default): uploads that ended early (disconnected, cancelled, timed out, failed: the rows of
    `Clear Incomplete`) leave the list by themselves. `Clear complete uploads after` (off by default) takes
    only the others. Both apply at once, also to rows that ended before the change.
  * `Download complete` (status bar, tray, sound, taskbar) is said once, when a download finishes; the finished
    downloads restored at a start say nothing.
* **Fonts** [ui-k]: a normal font larger than Tahoma 8 (Settings, Appearance, `Change Normal Font...`) makes the
  texts larger, not the windows: captions that do not fit their button or box shrink, at most to the
  standard size, instead of being cut off. The log names every font that was changed.
* **After a crash** [ui-k]: the next start says `OctoMX was not closed properly the last time; the downloads are
  being checked.`, also when it crashed while the networks started or stopped; after a crash at the very
  end of closing: `OctoMX stopped unexpectedly while it was closing the last time. Everything had been
  saved, nothing is lost.`
* **Problem report** [crash-1]: that notice has a second button, `Problem Report...`, and the Help menu has
  `Problem Report...` (macOS: also in the application menu). The window (560 x 440, title `Problem Report`) shows
  the whole text of the report, editable: the crash file, the system, the state of each network, the changed
  settings (names; values only of switches, numbers and choices; never tokens, passwords, the screen name, paths).
  `Include the last log lines` (off) adds them below; everything in them that is not a word of OctoMX's own
  messages is replaced (`<address 1>`, `<text 2>`). Buttons `Copy`, `Save...`, `Open GitHub` (the page for a new
  issue, with a title and a short text; the user pastes the report), `Close`. OctoMX sends nothing.
  [iss-11] (#37) After a stop without the safe quit or after a crash, the report also has `What it wrote about
  itself shortly before:` and the state file the last session kept (`<profile>/octomx.state`, written every
  minute, when heavy work starts and when OctoMX closes): the time, the memory in use and its peak, the free
  memory of the computer, open files, threads, what ran (`12 downloads, 3 running; verifying 2, 5 waiting to
  verify`, a library scan) and the last memory lines of the log. No names or paths are in it. The log has a line
  `memory: 412 MB in use (peak 530 MB), the computer has 5.1 GB free of 15.5 GB, 312 open files, 41 threads;
  largest: ...` every 5 minutes (and at once when the process grew by 256 MB or a quarter since the last line),
  with the biggest tables each part counts (library files and block hashes, downloads and their sources,
  search results, torrent file lists, eD2k connections, sources and remembered asks, Kad contacts, lookups and
  stored entries, BitTorrent torrents and peers, Gnutella connections, hosts and alternate sources, Soulseek
  peer links, addresses and searches; the sizes are estimates from the counts). A warning line names
  what grew most when OctoMX uses more than half of the computer's memory or grew in each of the last 6 hours
  (by more than 200 MB and 30 %), at most once an hour; on Linux memory freed inside the program is then given
  back to the system. When the computer has less than 10 % of its memory free, the kept file lists of torrents
  (at most 2,000 torrents at any time) are dropped and freed memory is given back, at most every 10 minutes,
  with a warning line. On Linux the kernel's own record of a process it ended for lack of memory (`dmesg`, the
  kernel journal) usually needs special rights to be read (`kernel.dmesg_restrict`), so OctoMX does not use it.
* **Status line** [ui-l] (issue #3): at the right end, before `Float`: `Downloaded 978 MB   Uploaded 107 MB   Free
  115 GB`: the file data since OctoMX started and the free space of the disk with the incoming folder. The page's own
  texts come first: with less room it reads `Down ...   Up ...   Free ...`, then only `Free ...`, then nothing. The tool
  tip has the whole text. The disk is read every 30 seconds while the window is shown, never by the window itself.
* **A folder for one download** [ui-l] (issue #17; a plain download and a double-click go to the incoming folder at once,
  as always):
  * Search menu: `Download To >` the folders used last (at most 8) and `Choose Folder...`; Transfers menu (empty part of
    the list): `Open Torrent File To >` the same.
  * A box `Incoming folder` / folders used last / `Choose another folder...` in File Download (beside `Save to a new file`)
    and in Add Link (`Save in:`).
  * Before the start, only for a folder chosen here: it must be there and writable (else it says why and nothing
    starts), and when the download does not fit on its disk `Download it all the same?` (default No).
  * A file that is in the list already: an unfinished one is saved in the chosen folder now, a finished one stays and
    the status line says where it is.
* **Transfers, more columns** [ui-l] (issue #18): `Down Speed`, `Up Speed`, `Uploaded (session)`, `Uploaded (total)` and
  `Ratio` (uploaded / size of the file) in both lists, hidden until chosen in the header's right-click menu; a layout
  kept by an earlier version stays as it is. The numbers are those of the file, over all networks together, the same on
  its download row and on every upload row of it; the total survives a restart. They sort like the others.
  [iss-1] (issue #25) Exception: `Up Speed` of the uploads list is the speed of that row's upload, to that user on
  that network (every row of the uploads list is one upload to one user; its tool tip says so). BitTorrent lists one
  row per peer we sent pieces to while it still wants pieces (`Queued` while our choker serves other peers); it ends
  15 s after the peer stopped wanting pieces or at once when it leaves, and a later upload to the same peer is a new
  row. [iss-48] (issue #48) On such a BitTorrent row `Down Speed` is that peer's own too: how fast it sends to us now
  (libtorrent's payload download rate of that peer); the uploads of the other networks know no such figure and show
  the file's. `Uploaded (session)`, `Uploaded (total)` and `Ratio` stay the file's on every row. The header's tool tip
  of `Down Speed` in the uploads list says both.
* **Soulseek** [slsk-1]: Settings ▸ Other Networks ▸ Soulseek. Group `Soulseek Network`: `Enable Soulseek` (on),
  `User name`, `Password` (dots), a text that says where the account comes from (the first login with a name
  nobody has creates it) and that a lost password cannot be replaced, `Server`, the button `Log In` with the
  network's state next to it. Group `Connection`: `Listen on port` (2234), `Use obfuscated connections when both
  sides can` (on). Typing never logs in: only `Log In` does, and every later start with exactly the name,
  password and server `Log In` was pressed for (after a change of any of them it waits for `Log In` again). When the same name logs in elsewhere the state says so and OctoMX stays out until
  `Log In` or the Networks page's Connect. The row on the Networks page says `Needs a user name and a password
  (Settings, Soulseek)` instead of `Disabled`. Search: `Soulseek` in the network menu and column; source rows show the
  user's speed and free slots. Private messages, Whois, Browse, Hotlist and Ignore work for its users; no rooms.
  [share-gnut] What others see of a shared file there is its whole folder path below the share: `OctoMX\`, the
  shared folder's own name and every folder under it (never the part of the path above the shared folder), in
  search results, in Browse and in the transfer; no text on the page says so.
* **I2P** [i2p-1] (issue #21; off by default, nothing below is shown in the menus while it is off):
  * Networks page, Connection Status box: a third line `I2P: Off` / `Starting` / `Connecting to the I2P network` / `Ready`
    / the reason of an error.
  * Settings, `I2P` (under Other Networks): `Use I2P` (`i2p/enabled`), what it hides and what
    not; Torrents: `New torrents` (`i2p/torrentMode`: Normal (no I2P) / Also over I2P (hides nothing) / Only over I2P),
    `Trackers inside I2P` (`i2p/trackers`; [iss-1] by default the open HTTP trackers inside I2P that answered when it
    was chosen, by their b32 address, no `udp://` (libtorrent cannot announce to them over I2P); a list kept as 5.12
    stored it follows the default, a changed one stays); its sub page `OctoMX over I2P`: `Connect` (`i2p/overlayMode`, the same three), what
    another identity means, `Name there` (`i2p/hiddenName`), `Find OctoMX users through the trackers inside I2P` (`i2p/overlayTrackers`, off, with
    a text of what the trackers then see); "only" is chat only (rooms, private messages) and a change to or from it waits
    15 to 60 minutes; each identity has rooms of its own (favourites, rooms open at exit: joined when it is connected, also
    after a change while running; the one that goes keeps those open at the change);
    I2P Router: `Pass on traffic of other I2P users` (`i2p/passTraffic`, on), `At most [32] KB/s` (`i2p/passKBps`),
    `Your own router` (`i2p/ownRouter`, its SAM bridge); under it a line that points to the sub page below.
  * [iss-10] (#38) Settings, `I2P Tunnels` (a sub page of `I2P`, which has no room left): group `Tunnels of Your I2P
    Addresses`, a text of what hops and tunnels do and that the default is 3 and 3, as OctoMX always used; `Inbound length [3] hops (0 to 7)`
    (`i2p/inboundLength`), `Outbound length [3] hops (0 to 7)` (`i2p/outboundLength`), each with a line under it that,
    while 0 is chosen, says that this direction is not hidden (`0 hops: what comes to you is not hidden...` / `0 hops:
    what you send is not hidden...`); `Inbound tunnels [3] (1 to 16)` (`i2p/inboundQuantity`), `Outbound tunnels [3]
    (1 to 16)` (`i2p/outboundQuantity`); a text that a change takes effect a moment later (1.5 s after the last
    change): the I2P sessions of the torrents and of the OctoMX network open again with the new tunnels, their I2P
    connections drop for a minute or two (the router and its transit settings stay, not said on the page). They reach libtorrent's SAM session
    (`i2p_inbound_length` ...) and the `SESSION CREATE` of the OctoMX network (`inbound.length=` ...).
  * Transfers, download menu of a torrent: `I2P >` with the same three; a change to or from "only" is quiet (no tracker
    is told that it stopped), the torrent shows `Starts at HH:mm...` and runs 10 to 30 minutes later. [i2p-616] (#70) For a torrent that
    ran on the normal network or found its files on the disk, `Only Over I2P` asks first (Warning, No is the default; one
    question for all selected, `%n of the selected torrents already ran...`): what its trackers and the others in the
    torrent saw there cannot be undone, and whoever saw both can tie the I2P address to that internet address and to the
    other "only" torrents; no goodbye is sent, so its trackers and the DHT may go on listing that address for a while; its
    files are taken out of the shared files on every network and changing it back does not share them again; a copy of
    the same files shared from another folder stays shared (round 2). Its tip says that it asks. A crash in the middle of
    a change leaves it "only": the engine writes "only" after the session and leaves it before it, so the open session
    never finds at its start a torrent the engine holds as "only"; one that could not go back there at the start (its
    files were moving, a shared file seeded as a torrent) says so in the status line (`... could not go back to "Only
    Over I2P", so it is no longer limited to I2P...`). Yes: it leaves the normal network as any other (no "stopped", none
    of its trackers there, no DHT, PEX, LSD, uTP or web seed), its files stay as they are (a finished one seeds at once,
    an unfinished one is checked on the disk), and its files are taken out of the shared files as for any "only" torrent. [i2p-2] What goes along to the other session: a pause (a paused torrent stays paused there
    until the user resumes it, also when the change comes right after the pause), `Seeding Paused`, the priority, the
    files it fetches, the names of its files (a change is refused while a rename of its files runs: once it has ended)
    and the download order (in order, first and last pieces first); there are no limits per torrent (the limits are
    the program's). Leaving
    "only" asks first (`Leave I2P`): its users then see the internet address and can tie it to the other "only" torrents,
    which share one I2P address. A mark after the name: `[I2P]` (only), `[+I2P]`
    (also). A torrent that is only there over I2P says `Waiting for I2P` while there is none. A new "only" torrent whose
    files are in its folder already (they did not come over I2P) stops before it takes them up:
    `Paused (its files were in its folder already, and they did not come over I2P...)`, with what to do.
  * Add Link: a box `Torrents:` with the same three for the links added now.
* **Links and Files** [iss-7] (the owner: magnet links still opened another program with every box
  ticked): Settings ▸ Miscellaneous ▸ `Links and Files`, a page of its own (the group left System
  Integration). Three boxes, `OctoMX opens magnet: links` / `OctoMX opens ed2k:// links` / `OctoMX
  opens .torrent files` (misc/associateMagnet, misc/associateEd2k, misc/associateTorrent), each with a
  line under it that says what the system does now, read from the system each time the page is
  shown and after every change: `The system opens them with OctoMX.` / `Now opened by <program>.` /
  `No program opens them now.`, and, where only the user can change it, what to do (Windows 11:
  "Default apps, OctoMX"; Windows 10: "Choose default apps by protocol / by file type"; macOS: Get
  Info on a .torrent file, Open with, Change All). The box shows whether OctoMX has the type, not
  the setting. Ticking a box does all the system allows (Windows: ProgIDs, the scheme keys,
  Capabilities and RegisteredApplications under HKEY_CURRENT_USER; Linux: the default in
  mimeapps.list and in every <desktop>-mimeapps.list that names another program, the desktop
  entry; macOS: Launch Services); unticking gives a type back only when OctoMX has it. A button
  `Default apps...` (Windows, macOS has none) opens the system page (ms-settings:defaultapps, on
  Windows 11 with ?registeredAppUser=OctoMX) and is the default button when only the user can
  change a type. [links-1] (6.01) On Windows a click on the box of such a type registers OctoMX for it
  and opens that page at once, and the line under the box says what to click there (`Opened Windows
  Settings: click MAGNET under OctoMX and choose OctoMX.`); before the click it says `Windows lets only
  you change this: check the box to open Windows Settings and choose OctoMX there.` The lines are read
  again whenever the dialog or the program is activated, so a box is ticked after the user chose
  OctoMX in Windows Settings. A note says that Firefox keeps its own choice for links (Settings, Applications).
  Below: `Check these associations at every start` (misc/checkAssociations). Every control has a tool
  tip. The Setup Wizard's association box says which program has the types now. At start the log
  has one line per type: "OS integration: magnet opens with ...".
  [pkg-1] Installed by the Debian/Ubuntu package (a menu entry in the system's applications folder
  that lists the three types): a note under the boxes, "Installed for all users by a system package,
  OctoMX is registered for these links and files. Whether it opens them is each user's choice: the
  boxes above change it for you only." (with a tool tip). The system's entry counts as OctoMX's (its
  Exec reaches this program, also through /usr/bin/octomx or the PATH); ticking a box writes only the
  user's default (no copy of the entry in the user's folder); unticking while the system's cache would
  still pick OctoMX adds it to the user's `[Removed Associations]`, and ticking again takes that away.
* **A Rats start that finds no peer** [iss-7] says what it waits for in the Networks list: `Connecting... (no DHT:
  only the bootstrap peers and the peers known from before)`, `Connecting... (DHT: asking the routers)`,
  `Connecting... (DHT: 0 nodes after 60 s: is UDP blocked?)`, `Connecting... (DHT: 143 nodes, no rats-search peers
  found yet)` or `Connecting... (DHT: 143 nodes; 3 rats-search link(s) closed at once: <reason>)`. While it has no
  peer the log has one line a minute (ports, DHT nodes, known peer addresses, links closed). After 90 s with no
  peer and at least 8 DHT nodes the Rats node starts again once with a new peer id (peers that still hold a link
  of an earlier run refuse the old one). The OctoMX network adds the DHT the same way: `Connecting... (DHT: 12
  node(s))`, `Connected (no other OctoMX users found yet; DHT: 0 nodes after 75 s: is UDP blocked?)`. The
  Connection Test shows no DHT line when the DHT is off and names the DHT on a shared UDP port.

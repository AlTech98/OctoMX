# OctoMX themes

A theme changes how every OctoMX window looks: the colours of the windows and of the lists, the shape
of buttons, fields, tabs and menus, the fonts, the icons, pictures behind a few parts of the main window
and the alert sounds. OctoMX 6.00 and newer read themes.

## Using themes

* **Choose a theme**: Settings > Appearance > `Theme:`, or Settings > Appearance > Themes (select one and
  press `Apply`, or double-click it), or right-click the tray icon > `Theme`, or right-click the
  Settings button > `Theme`. The new look is used at once in every window.
* **Built-in themes**: `Classic` (the look OctoMX always had: gray Windows 2000 chrome and black lists;
  every new and every updated copy starts with it), `Classic Light` (the same chrome with white
  lists), `Modern Dark` and `Modern Light` (flat controls with round corners, thin scroll bars, the
  system's own font with smooth edges).
* **Follow system**: Classic or Classic Light by the light or dark setting of the operating system,
  switching live when the system switches. Only used when you choose it.
* **Install a theme** someone gave you: double-click the `.octotheme` file, drop it on the OctoMX
  window, or use Settings > Appearance > Themes > `Install From File...`. OctoMX first shows its name,
  author and a preview and asks before it installs and uses it. A theme from someone else asks
  `Keep This Theme?` right after it is applied; without an answer OctoMX goes back to the theme you
  had after 15 seconds, and if OctoMX ends while the question is open (closed, crashed, killed), the
  next start goes back to that theme too and says so in the status bar. All ways in are the same: the file is read once, checked, shown, and the bytes
  you were shown are the ones installed (a file changed while the question is open changes nothing).
* **Names are shown as written.** The name, author, description and notes of a theme are shown as
  plain text in one line: markup such as `<b>` is shown as those characters, never drawn, and nothing
  in them is fetched. Characters that show nothing (control and format characters, blank fillers)
  are left out, at most two accents sit on one letter, and a name in a right-to-left script is kept
  apart, so it cannot move the words of OctoMX around it. In the Theme menus the built-in themes come first; installed themes follow
  after a line, marked `(installed)`, so an installed theme named `Classic` is never taken for the
  built-in one.
* **Your own colours and fonts stay.** OctoMX notes every colour or font you set in Settings >
  Appearance (or by a script or an import), also when it happens to be the value of some theme, and
  keeps it through every theme switch, export and install. The Themes page tells how many you set;
  `Reset To Theme` gives every colour and font the value of the theme in use, the `Reset` of a page
  (or of one setting on the Advanced page) the ones it covers. In a run started with
  `--theme <file or folder>` the theme shown is not stored: Reset then gives your settings the values
  of your stored theme (the page says which), and the screen keeps showing the theme you try.
* **A newer copy** of an installed theme (the same id in its `theme.ini`) replaces it, and the install
  question names the installed theme it replaces (its name and author). A different theme whose id is
  already taken is installed next to it under a free name (`-2`, `-3` ...).
* **Remove** an installed theme on the Themes page. The built-in themes cannot be removed.
* **Export Current Look As Theme...** saves the look you see now (the theme with your own colours and
  fonts) as a theme file, to keep it or to give it to someone else.
* **Installed themes** are in the folder `themes` of your OctoMX profile (`Open Themes Folder` shows it).
  A theme in a folder is not installed: copy the folder that holds `theme.ini` into the themes folder.
  There the folder's name is the theme's id (`a ... z`, `0 ... 9` and `-`).

### If a theme makes OctoMX hard to use

* Right-click the tray icon > `Theme` > `Classic` (the tray menu is drawn by the system on most desktops).
* Or start OctoMX once with `--theme classic`, for example `octomx --theme classic` (Windows:
  `OctoMX.exe --theme classic`). The theme Classic is chosen and stays chosen; no installed theme is
  read at that start.

## Making a theme

A theme is a zip archive with the extension `.octotheme`. It holds a text file `theme.ini` and,
optionally, PNG pictures and WAV sounds. The simplest start: Export Current Look As
Theme..., then unpack the file and change `theme.ini`. The built-in themes are also examples; they are
in the source tree under `src/ui/res/themes/<name>/`.

To try a theme while you work on it, start OctoMX with the folder or the file:
`octomx --theme path/to/my-theme` (the folder that holds `theme.ini`). It is shown for that run only:
nothing is installed and nothing of it is ever stored (not by a Reset either, see above), so the next
normal start shows your theme and your own colours and fonts exactly as before. Choosing a theme in
that run ends the trial. To pack it, zip the folder (Explorer: Send to > Compressed folder; Finder:
Compress) or its contents and rename the zip to `my-theme.octotheme`: `theme.ini` must be at the top of
the archive or in its only folder (that folder's name does not matter).

### theme.ini

UTF-8 text in sections. `key = value` lines; lines starting with `;` or `#` are comments. Keys are
case-sensitive as written here. Colours are `#rrggbb` or `#rgb`. A key the theme leaves out keeps its
Classic value, so a theme names only what it changes. Unknown keys and sections are reported when the
theme is installed and otherwise ignored.

```ini
[theme]
format = 1                 ; the theme format (OctoMX 6.00 reads format 1; a newer format is refused
                           ; with "Update OctoMX to use it")
name = Night Sky           ; required, at most 60 characters, shown as plain text
author = Ann               ; shown in the list
version = 1.0
description = Deep blue with white text.
id = night-sky             ; optional: a ... z, 0 ... 9 and -; the file name in the themes folder
                           ; (made from the name when missing). The ids of the built-in themes,
                           ; system, ids starting with file- and the Windows device names (con,
                           ; prn, aux, nul, com1 ... com9, lpt1 ... lpt9) get -user added
made-for = 6.00            ; the OctoMX version it was made for (information)
variant = dark             ; dark or light: which list colours it is closest to (made from the list
                           ; background when missing; scripts that read ui/colorTheme see it)
preview = preview.png      ; a picture for the list and the install question (else OctoMX draws a
                           ; sample from the colours and the shape)
```

#### [chrome]: the colours of the windows

| key | what | Classic |
|---|---|---|
| face | windows, panels, the gray chrome | #d4d0c8 |
| button | push buttons, page buttons, tabs (face when missing) | #d4d0c8 |
| light | the light side of bevels | #ffffff |
| shadow | the dark side of bevels, etched lines | #808080 |
| darkShadow | the outer dark side of bevels | #404040 |
| text | window, label and button text | #000000 |
| disabledText | text of disabled controls, hints in empty fields | #808080 |
| base | text fields, check boxes, the Settings lists | #ffffff |
| baseText | text in fields | #000000 |
| highlight | menu selection, selected text in fields | #0a246a |
| highlightText | text on highlight | #ffffff |
| tooltip / tooltipText | tool tips | #ffffe1 / #000000 |
| link / linkVisited | links | #0000ff / #800080 |
| selectedTab | the page button or tab that is selected | #ffffff |
| menu / menuText | menus (flat shape) (face / text when missing) | #d4d0c8 / #000000 |
| border | outlines of the flat shape (shadow when missing) | #808080 |
| accent | focus, default button, checked boxes of the flat shape (highlight when missing) | #0a246a |
| scrollTrack / scrollThumb | thin scroll bars | #eae8e4 / #d4d0c8 |
| findMark / findMarkBorder | the marks of Settings' search | #fff28c / #c09000 |

#### [colors]: the colours of the lists, chat rooms and graphs

The same colours as Settings > Appearance, by the last part of their settings key:
`listBackground listText listSelectedBackground listSelectedText listGrid listHeaderText partialText
bitrateLow bitrateMedium bitrateHigh speedSlow speedMedium speedFast available unavailable pingGood
pingMedium pingBad matchIncomplete canJoinDownload currentlyDownloading alreadyShared networkLabel
slotOne channelName channelUsers channelTopic ignoredText hotlistHeader hotlistTemporary inactiveText
suspectText transferActive transferQueued transferComplete transferError transferPaused
transferConnecting transferNegotiating transferRemoteQueued transferBusy transferCancelled progressBar
progressBackground progressActive userOnline userOffline serverConnected serverConnecting
serverDisconnected chatBackground chatText chatOwnName chatOtherName chatAction chatJoin chatPart
chatTopic chatMotd chatSystem chatPrivate chatError chatTimestamp chatLink chatInputBackground
chatInputText chatUserListBackground chatUserListText chatUserAdmin chatUserVoiced graphBackground
graphGrid graphDown graphUp graphText graphOverlay graphPackets graphIncomingPeers graphOutgoingPeers
graphServerIn graphServerOut graphOther statusLedOn statusLedOff statusLedConnecting statusLedError
newsBackground newsText newsLink`. The theme `Classic Light` (src/ui/res/themes/classic-light)
lists every one.

#### [shape]

| key | values | what |
|---|---|---|
| bevel | classic, flat | flat: outlines instead of 3D bevels, no embossed disabled text |
| border | 1 ... 3 | width of the outlines (flat) |
| radius | 0 ... 8 | corner radius of buttons, page buttons, tabs, fields, drop-down lists, menus, tool tips, group boxes (flat) |
| header | classic, flat | list column headers without bevels |
| scrollbar | classic, thin | thin: no arrow buttons, a narrow rounded thumb |
| scrollbar-width | 8 ... 16 | width of the scroll bars (16 in Classic, 10 when thin and not given) |
| row-padding | 0 ... 8 | extra height of every list row |

The layout of the windows (where every control is, and its size) is not part of a theme: it stays the
classic one, scaled by Settings > Interface > Interface size.

#### [fonts]

```ini
normal = @system, 8            ; buttons, labels, menus, list headers
dynamic = Verdana, 8           ; the lists
large = @system, 9, bold       ; the news bar, titles
antialias = yes                ; smooth font edges (yes / no; missing: Settings > Interface decides)
```

`Family, points[, bold][, italic]` with 6 to 24 points: a font installed on the computer (or the
Tahoma that comes with OctoMX). `@system` is the operating system's own UI font; it is made as small
as needed for texts to fit where Tahoma 8 fits. A family that is not installed falls back to the
system's choice. A font you chose in Settings > Appearance wins over the theme's.

OctoMX does not use font files from themes. Font files are the largest attack surface a theme could
bring (the font engines of the systems run programs stored in the font), and checking their tables
does not make those programs safe. So a `.ttf` / `.otf` file in a theme is never opened, and a key
`files =` is ignored with a note when the theme is installed.

#### [icons]

`name = icons/name.png` replaces the icon of that name. A picture `icons/name@2x.png` and
`icons/name@3x.png` next to it is used at larger interface sizes. Names: `networks sharedfiles chat
search hotlist transfers bandwidth ignored settings help sharefolder unsharefolder refresh
sharedfiletypes scanformedia opennewsearch searchtab listchannels channeltab browse folder file` (the
page buttons and toolbars), `tray` (the tray icon) and `information` (the update boxes). The program's
own icon (window title, taskbar, installer) is not themable. Pictures are `.png` files only; at 1x
at most 85 x 85 pixels (the icons are 16 to 32 pixels), at 3x at most 256 x 256.

#### [pictures]

```ini
toolbar = pictures/strip.png    ; behind the news bar and the page buttons
list = pictures/lists.png       ; the empty part of every list, below the last row
newsbar = pictures/news.png     ; inside the news bar
about = pictures/about.png      ; behind the About box
toolbar.mode = tile             ; tile (default), stretch or center, for each picture
```

PNG, at most 4096 x 4096 pixels. Keep pictures calm: OctoMX checks the average colour of the news bar
and About pictures against the text drawn on them and reports a picture that makes the text hard to
read when the theme is installed. The list picture is drawn only where there are no rows.

#### Pictures: what OctoMX reads

Every PNG a picture program saves is read: any colour type and bit depth, interlaced or not, with or
without transparency. 16-bit pictures are rounded to 8 bits a channel (to the nearest
value, so a 16-bit gradient shows steps of 1/255); colour profiles, gamma and the
other colour hints are ignored (the picture is shown with its plain values), and so are texts,
animation and anything after the end of the file. A picture is refused when it breaks the PNG rules:
a palette in a gray picture, a palette with more colours than its bit depth holds, a pixel that uses a
colour that is not in its palette, a transparency part of the wrong length, before the palette or with
a colour larger than the bit depth holds, any part before the header (IHDR), image data split by
other parts, more or less image data than its size needs, a damaged or truncated file (a wrong
checksum on a part that is used, or a cut end). The message names the file and the reason. The way out is always the same: open the
picture in any picture program and save it again as PNG.

#### [sounds]

`message`, `online`, `download` = a WAV file (PCM, 8 or 16 bit, mono or stereo, 8000 to 48000 Hz,
at most 10 seconds and 2 MiB; one `fmt ` part before one `data` part, the RIFF size equal to the file
size). OctoMX plays a copy rebuilt from those two parts only (other parts such as `LIST` are left out);
on Linux and macOS the copies are files in the folder `theme-sounds` of the profile, deleted when the
theme is no longer in use (and at every start, whatever the theme in use does not need). Used for the alerts that are set to the standard sound in Settings >
Incoming Msgs & Privacy and the hotlist and download notices.

## Checks and limits

Every theme is checked before it is installed or shown; a theme that fails a check is refused with a
message that says why, and the look stays as it was.

* The file: a regular file (or a folder of regular files: no links, pipes or devices), at most
  16 MiB, counted as it is read; at most 256 files; one unpacked file at most 8 MiB, all together at most
  32 MiB; a file larger than 64 KiB may not be packed more than 100 times smaller (archive bombs);
  only stored or deflated files; no encryption, no ZIP64, no split archives.
* Names: plain relative paths of letters, digits and `_ . @ -`, at most 4 folders deep and 120
  characters; no `..`, no absolute or drive paths, no backslashes, no links, no two names that differ
  only in case; no name that Windows opens as a device (`con prn aux nul com0 ... com9 lpt0 ... lpt9
  conin$ conout$ clock$`, with any extension), refused before anything is opened. Only `.ini .txt .md .png .wav` files (and `.ttf .otf`, which are not used): no
  archives or programs inside.
* `theme.ini`: at most 64 KiB and 2000 lines, values at most 1000 characters.
* Pictures are read by OctoMX itself; no picture library sees a byte of a theme. The PNG parts
  (chunks) are walked first: the header must come first and say a size within the limits, every
  checksum must be right, nothing may follow the end, a required part OctoMX does not know is refused;
  only the header, palette, transparency and image data are used, text, colour profiles, animation and
  every other optional part are skipped unread. The image data is unpacked into exactly the rows the
  header gives (for an interlaced picture the seven passes): it must end right after the last row,
  with nothing after it, and unpacking stops at the first byte too many, so a picture costs the time of
  its pixels, never more. A colour outside the palette is refused. All pictures of a theme together may
  take 128 MiB once opened (4 bytes a pixel); opening one takes nothing more than the picture itself.
  A picture that several icons or areas name is opened once.
* Memory: the list of themes keeps the texts and a small preview (at most 576 x 360) of each theme,
  32 MiB of previews at most; one theme read in full besides the one on the screen (the one just
  installed or selected for Apply). Going back to Classic gives the memory of the pictures back.
* Sounds: see [sounds] above; a sound is rebuilt, never passed on as it came.
* Colours that make text hard to read (contrast below 3:1, for example list text on the list
  background or the selection) are reported when the theme is installed; you can still use it.

## For the record: what OctoMX keeps

* `ui/theme`: the chosen theme (`classic`, `classic-light`, `modern-dark`, `modern-light`, the id of
  an installed theme, or `system`).
* `ui/themeApplied` (hidden): the theme the colour and font settings were made for.
* `ui/themeToConfirm` (hidden): while `Keep This Theme?` is open, the theme to go back to (written
  before the question shows; the next start goes back to it if OctoMX ended before the answer).
* `ui/themeOwn` (hidden): the colours and fonts you set yourself (their settings keys). A theme
  switch never changes them.
* `ui/colorTheme` (hidden): the 5.x setting, kept in step (`dark`, `light` or `system`). Setting it
  still works: dark chooses Classic, light Classic Light.
* Updating from 5.x changes nothing you see: a profile with the dark lists gets Classic, one with the
  light lists Classic Light, one that followed the system keeps following it, and every colour and font
  you had changed stays: once, at that first start, a value that differs from the table the colours were
  made for is noted as yours.

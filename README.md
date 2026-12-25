<p align="center">
  <img src="docs/logo.png" width="128" height="128" alt="The OctoMX logo: a pink octopus hugging the green MX badge">
</p>

<h1 align="center">OctoMX</h1>

<p align="center"><strong>The most innovative P2P app: 90s style, brought into the future.</strong></p>

Remember the gray window, the black lists and the green text? OctoMX is a file-sharing client
with the **classic WinMX-style interface** of the 90s file-sharing clients (search, transfers,
chat rooms, hotlist, the lot), plugged into the networks that are alive today.

* **One search, every network.** BitTorrent, eD2k and Kad, Gnutella, Soulseek, HTTP(S) mirrors, torrent
  indexes, the rats-search network and OctoMX's own peer network answer the same query, merged
  into one result list.
* **One download, many networks.** A single file can be fetched from several networks at the same
  time (one block from BitTorrent, the next from Kad or a web mirror), and every block is
  verified before it is kept.
* **One click.** The first-run wizard switches everything on; after that, double-click a result
  and it downloads.
* **Verify File, Restart Download.** A finished or paused download can be checked again on the
  disk (right-click it, Verify File): only the blocks that are damaged are downloaded again, the
  file stays where it is. Restart Download throws away what was received and starts from zero.
* **Edit Trackers.** Right-click one or several torrents: see their trackers and what they say, add,
  change, remove or replace them.
* **Rename.** A download, a finished file or a seeding torrent gets the name you want (F2 in
  Transfers); a torrent keeps its info-hash and goes on seeding under the new name.
* **Careful with your files.** Closing waits until every download is written to the disk, an
  update never interrupts a write, and after a crash or a power cut the unfinished downloads are
  checked before they continue.
* **Its own network for the social part.** Chat rooms, private messages, browsing a friend's
  shared files and direct transfers run over a new, serverless OctoMX peer network.
* **Your language, your look.** English, Italian, Spanish, French, German, Brazilian Portuguese
  and Russian. Four built-in themes (Classic, the look OctoMX always had, stays the default) and
  themes made by users, installed from one `.octotheme` file.
* **Looks like 2001, runs on 2026 hardware.** Native Qt 6 application for Windows 10/11, Linux and
  macOS; the archives need no installer, and Debian and Ubuntu also get a package. No ads, free
  software.

OctoMX is an independent open-source program: it is **not affiliated** with, endorsed by or
derived from the original WinMX or its makers (Frontcode Technologies), and contains none of its
code; WinMX is named only to describe the style of the interface. Its artwork is original pixel
art, and it cannot connect to the network of the original WinMX (WPN).

**Use it legally.** OctoMX was not made to promote piracy or the exchange of illegal or
copyright-protected material. It is one of many peer-to-peer programs: a general tool that lets
anyone exchange legal content (free software, public-domain and openly licensed works, your own
files) across several networks. What you search for, download and share is your choice and your
responsibility; the authors are not responsible for the content exchanged with it. At the first
start the program asks you to accept these terms before it connects to any network. See
[Legal](#legal).

Version 6.16 for Windows 10/11 (64-bit), Linux (x86_64) and macOS 14.4 or newer. Website:
https://octomx.com (downloads, also as torrent, magnet and eD2k links). Project page:
https://github.com/robtacconelli/OctoMX

> **Licence:** OctoMX is free software under the **GNU General Public License v3.0 or later**
> (`LICENSE`, the GPL's COPYING file; credits and adapted code in `NOTICE`). Third-party
> components keep their own licences (`THIRD-PARTY-NOTICES.txt` in the packages). See
> [Legal](#legal).

## OctoMX at a glance

Plain facts about this version that you can check in the program. Where something has a limit, the
table says it; everything else that is missing or untested is under [Known limitations](#known-limitations).

<!-- facts:begin: the same rows as the section #facts of website/index.html (tools/site/check.py compares them) -->

**Networks: what OctoMX does on each**

| Network | Search | Download | Share your files | Chat | Browse a user's files |
|---|---|---|---|---|---|
| **OctoMX (own peer network)** | Yes | Yes | Yes | Rooms and private messages | Yes |
| **BitTorrent** | Through Web and Rats | Yes: torrents and magnet links | Yes: what you seed; shared folders only with `Also seed shared library files as torrents` (off by default) | No | No |
| **eD2k** | Yes | Yes | Yes | No | No |
| **Kad** | Yes | Yes: sources for eD2k files | Yes; firewalled only once a buddy is found | No | No |
| **Gnutella** | Yes | Yes | Yes | No | Yes |
| **Soulseek** | Yes, with an account of your choice | Yes | Yes | Private messages, no rooms | Yes |
| **ed3k (preview)** | Yes | Yes | Yes; not partly downloaded files | No | No |
| **HTTP** | No | Yes: http(s) links and web mirrors | No | No | No |
| **Web (torrent index sites, Internet Archive)** | Yes | Through BitTorrent and HTTP | No | No | No |
| **Rats (rats-search network)** | Yes | Through BitTorrent | No | No | No |

**Searching**

| | |
|---|---|
| One search | Goes to every network that is on; the answers come in one list. |
| The same file on several networks | One row (for example `BT+eD2k+Kad`), matched by hash, or by size, extension and name. |
| File types | All, Audio, Video, Pictures, Documents, Software, Archives, Disc Images. |
| Filter | A "Filter results" field narrows the list of results. |
| Results | Up to 2,000 per search by default (50 to 20,000); when the list is full, the status line says how many files the networks found in all. |

**Transfers**

| | |
|---|---|
| One file, several networks | A download takes blocks from every network that has the file, at the same time. |
| Verification | Every block is checked before it is kept. Verify File checks a file on the disk again and fetches only damaged blocks; at most 2 files at once, one per disk. |
| Resume | Unfinished downloads go on after a restart; after a crash or a power cut they are checked first. |
| Preview | Plays what is on the disk of a file that is still downloading, with your preview player; sequential order on request. |
| Rename | Downloads, finished files and torrents, also while they seed; a torrent keeps its info-hash. |
| Links and torrents | magnet:, ed2k:// and http(s):// links and .torrent files; Add Torrent... and Add Link... buttons; Select Files and Edit Trackers for torrents; Other Files Of This Torrent... takes more files of a torrent into the download of one of its files. |
| Downloads at once | 40 by default (1 to 500); torrents: 5 active by default (1 to 100). |
| Upload slots | 3 by default for the OctoMX network, eD2k, Gnutella, Soulseek and ed3k together; BitTorrent has its own, 40 by default. |
| Bandwidth limits | One download and one upload limit for the whole program, and a weekly schedule with other limits; no limit per network. |

**Sharing**

| | |
|---|---|
| What is shared | Nothing until you add shared folders, except completed downloads (shared by default, can be turned off). |
| Where | The OctoMX network, eD2k, Kad, Gnutella, Soulseek and ed3k. BitTorrent seeds your torrents. Each shared folder can be switched off for any of these networks (right-click, Networks). |
| Torrents seeding at once | 50 of your finished torrents by default (0 to 500); shared files offered as torrents are not counted and seed for as long as they are shared, and so are finished torrents you removed from the list with their files kept. |
| Who may browse your files | Everyone (default), your hotlist, or nobody. On Gnutella the hotlist choice means nobody. |
| Where a file is published | Shared Files: the Published column and Where Is This Shared? (right-click) show for each network whether others can find the file, or why it waits or is left out. |
| Without an open port | Searching and downloading work. On eD2k and Kad only users with an open port can download from you; Kad publishes your files only once a buddy is found. ed3k reaches users without an open port through its routers (hole punching). |

**Privacy and safety**

| | |
|---|---|
| I2P | Optional, off by default. Torrents work fully over it; the OctoMX network over I2P is chat only. Tunnel length and number can be set. Slow. ed3k is off while Only over I2P is chosen for new torrents or for the OctoMX network. |
| Proxy | SOCKS5 or HTTP for the whole program; what cannot go through it does not run while it is set. No SOCKS4. |
| Network adapter (VPN) | Every network keeps to the chosen adapter and stops within about two seconds when it goes away. |
| Encryption | BitTorrent and Gnutella (TLS) when the other side can, eD2k obfuscation (on by default), Kad with known contacts, the OctoMX network and ed3k (QUIC with TLS 1.3) always; the OctoMX network's private messages end to end. None of it hides your address. |
| Text from other users | Names and messages from other users are always shown as plain text. |
| Problem report | Never sent by the program. You see and change the whole text; log lines only if you tick them, with every user value replaced. |
| Updates | Installed only when the Ed25519 signature of the checksum list and the SHA-256 of the package match. |

**Interface**

| | |
|---|---|
| Look | The classic WinMX-style window: gray chrome, black lists, coloured text. |
| Themes | Classic (default), Classic Light, Modern Dark, Modern Light, and themes from `.octotheme` files; export of your own look. |
| Languages | English, Italian, Spanish, French, German, Brazilian Portuguese, Russian; a change takes effect after a restart. |
| Interface size | Automatic, 100, 125, 150, 175, 200, 250 or 300 %, after a restart. |
| Users | Hotlist and whois on the OctoMX network and Soulseek; an ignore list. |

**Platforms and packages**

| | |
|---|---|
| Windows | Windows 10 and 11, 64-bit: a zip, nothing is installed. Not code-signed. |
| Linux | x86_64 archive (tar.xz), glibc 2.38 or newer; X11, on Wayland through XWayland. |
| Debian and Ubuntu | A .deb for Ubuntu 24.04 and Debian 13 or newer, and an APT repository for its updates. |
| macOS | macOS 14.4 or newer, one app for Apple silicon and Intel. No Apple Developer ID signature. |
| Updating | Windows and the Linux archive: updates itself (or asks, or only tells, or does not check). macOS: tells you. The .deb: the package manager. |

**For other programs**

| | |
|---|---|
| Local API | Off by default; HTTP with a token, on this computer or, if you allow it, your home network. Search, download, stream audio and video to a player, list, pause, resume, rename and remove downloads. |
| Command line | Links and .torrent files given to `octomx` go to the copy that is already running with the same profile. |

**Licence and cost**

| | |
|---|---|
| Licence | GNU General Public License v3.0 or later; the source is on GitHub. |
| Cost | Free, no ads. |
| Telemetry | None: no usage statistics, no crash uploads. |
| What it contacts on its own | GitHub for the update check (once a day; one that got no answer again after 5 minutes, 30 minutes, then every 2 hours; can be turned off); for the networks that are on, their server lists, host caches, DHT routers, the ed3k nodes of the list built into OctoMX and public STUN servers; the web index sites once at start (can be turned off). |

<!-- facts:end -->

## Support the project

OctoMX is free and has no ads. If you would like to support my projects, you can leave a tip at
https://ko-fi.com/robtacconelli. Thank you.

## Screenshots

The Windows build (run under Wine with the Windows 2000 colours). The first five
pictures are real network data; peer addresses are covered with grey bars. The only content
searched for and downloaded is the open film Big Buck Bunny (Blender Foundation, CC BY).
`tools/shots-readme.sh` retakes them all.

The Networks page, the first page you see, with the networks connected:

![Networks page: Ready, 8 networks online](docs/screenshots/networks.png)

A search for Big Buck Bunny, answered by BitTorrent, eD2k, Kad and the Internet Archive. The same
file found on several networks is one row (here `BT+eD2k+Kad`, opened to show where it was
found); the "Filter results" field narrows the list:

![Search results for Big Buck Bunny from several networks, one merged row opened, filtered](docs/screenshots/search.png)

A merged row downloading: one download fed by an eD2k source, a BitTorrent swarm and the Internet
Archive's HTTP mirror at the same time, with one line per source and per network. The bar in the Status column is a map of the file: blue
parts are on disk and verified, green ones are arriving right now. A download limit of 450 KB/s
is set (title bar). In the Classic theme and in the Classic Light theme:

![Transfers page: one download with a line per network and the map of its parts, Classic theme](docs/screenshots/transfers.png)

![The same Transfers page in the Classic Light theme](docs/screenshots/transfers-light.png)

The Bandwidth page during that download. After the first seconds a download limit and then an
upload limit were set (the dashed lines): the rate runs along them:

![Bandwidth page: incoming and outgoing graphs with the limit lines](docs/screenshots/bandwidth.png)

A chat room, the Connection Test window and the first page of the Setup Wizard, shown with the
built-in demo data:

![Chat room with user list (demo data)](docs/screenshots/chat.png)

![Connection Test: ports, port mapping and reachability per network (demo data)](docs/screenshots/connection-test.png)

![Setup Wizard, first page: recommended settings in one click](docs/screenshots/wizard.png)

## Download and start

| | |
|---|---|
| **Windows** | Unzip `OctoMX-6.16-win64.zip` anywhere and double-click `octomx.exe`. Nothing is installed. Windows Firewall may ask whether OctoMX may accept connections. |
| **Linux** | `tar xf OctoMX-6.16-linux-x86_64.tar.xz` and run `OctoMX-6.16-linux-x86_64/octomx`. Qt does not need to be installed. Run `./install-desktop-entry.sh` once for a menu entry and icon. |
| **macOS** | Unzip `OctoMX-6.16-macos-universal.zip` (one app for Apple Silicon and Intel Macs, macOS 14.4 or newer) and drag `OctoMX.app` into Applications. The first time, right-click `OctoMX.app` and choose **Open**, then **Open** again (on macOS 15: System Settings > Privacy & Security > **Open Anyway**): the app has no Apple Developer ID signature. `README-mac.txt` in the archive has the details. |

`SHA256SUMS` next to the archives has their checksums.

### Debian and Ubuntu: the package

From 6.00 on, each release also has `octomx_<version>_amd64.deb`, for Ubuntu 24.04 or newer and
Debian 13 or newer (x86_64). It holds the same program as the Linux archive, installed in
`/opt/octomx`, with `octomx` on the PATH, a menu entry, icons and the magnet:, ed2k:// and
.torrent types offered to every user, and OctoMX theme files (.octotheme) opened by OctoMX. Either way below works; the second one gets updates
without downloading anything by hand. The package passes Debian's own package check (lintian), and both ways
were tested on Ubuntu 24.04 and on Debian 13; on Debian 12 apt refuses the package, because its system
libraries are too old, and changes nothing.

1. Download the `.deb` of the release and, in its folder:

   ```sh
   sudo apt install ./octomx_6.16_amd64.deb
   ```

   The package also adds the OctoMX APT repository (`/etc/apt/sources.list.d/octomx.sources`,
   which holds the repository's key, and a pin in `/etc/apt/preferences.d/octomx.pref` that lets
   the repository give the `octomx` package and nothing else), so later versions come with the
   system's updates.
   apt may end with "Download is performed unsandboxed as root as file ... couldn't be accessed
   by user '_apt'": a notice about the file in your home folder, the package is installed.

2. Or add the repository first and install from it:

   ```sh
   sudo wget -qO /etc/apt/sources.list.d/octomx.sources https://octomx.com/apt/octomx.sources
   sudo apt update
   sudo apt install octomx
   ```

   `octomx.sources` is the same file the package installs: the repository's address and, under
   `Signed-By`, its key, which apt then trusts for this repository only (no separate key file in
   `/etc/apt/keyrings` or `/usr/share/keyrings`). The key's fingerprint is on
   https://octomx.com/#dl-deb. It signs the repository's index; apt checks the size and SHA-256 of
   the package against that index.

In the package OctoMX only tells you about a new version (Check for Updates and the automatic
check): the package manager installs it, with `sudo apt update && sudo apt upgrade` or the
system's software updates. The self-updater settings are shown but not available.
`sudo apt remove octomx` removes the program; `sudo apt purge octomx` also removes the repository
entry and the pin. Neither touches your profile, settings or downloads in your home folder.
Turning the repository off without removing the package: set `Enabled: no` in
`/etc/apt/sources.list.d/octomx.sources` (updates of the package keep that change).

Moving from the archive to the package: run `./install-desktop-entry.sh --remove` in the old
folder first (its menu entry in your home folder would otherwise hide the package's), then
install the package; your profile in `~/.local/share/OctoMX` is used as it is. A portable folder
(with `portable.txt`) keeps its profile in its `profile/` folder: start the package once with
`octomx --profile <old folder>/profile`, or move that folder's contents to `~/.local/share/OctoMX`.

The Linux bundle needs glibc 2.38 or newer and a libstdc++ from GCC 14 or newer (for example
Ubuntu 24.04, Debian 13, Fedora 40 and later), plus the normal desktop libraries (X11/xcb,
xkbcommon, fontconfig, freetype, OpenGL/libglvnd, glib 2, D-Bus) and OpenSSL 3 for HTTPS.
It uses X11; on Wayland desktops it runs through XWayland. `docs/RELEASE.md` describes how the
bundle is checked (`tools/release/verify-linux.sh` prints the exact list for a build).
On Linux OctoMX keeps the C library's memory pools to two, so memory it frees goes back to the
system instead of staying with the program (a `MALLOC_ARENA_MAX` you set yourself is kept).

### Updating from 6.10

* **Deleting is for good.** OctoMX no longer moves files to the Recycle Bin or the trash. Every delete
  asks first and says what goes. A delete that 6.10 left waiting for the trash is not done: its files
  stay, and a box names their folder.
* **A one-time clean-up** of what older versions kept runs in the background after the first start,
  once the library has looked through every shared folder, in small steps (it goes on at the next
  start if you close OctoMX). It removes what no longer means anything: most sources of finished
  downloads (their BitTorrent sources, web mirrors, sources from a link and the last 20 others stay),
  hash links and upload totals that belong to no download, torrent or known file, the hashes of files
  that are no longer shared (after 90 days) and their ed3k hash trees (after a day of running; read
  again if you share the file again), update packages of this version or older, routers
  not seen for 90 days, switches of web index sites that were removed, and logs beyond the number you
  keep. A file that is missing keeps its data for 90 days; the files of a shared folder whose drive is
  not connected keep theirs. The log says once what was removed. The database file does not get
  smaller: the freed space is used again. 6.10 can still open the profile.
* **Shared files as torrents:** with `Also seed shared library files as torrents` on, a file that its
  own torrent seeds in Transfers loses the second torrent 6.10 had made of it.
* **Torrents you removed under 6.10 or older** are not seeded with their original torrent. Add the torrent
  again if you want to seed it.
* **Going back to 6.10** ignores the networks switched off for folders (6.10 does not know them): it
  offers every shared folder on every network. 6.11 applies them again at its next start. A torrent you
  removed from the list under 6.11 seeds there too, while its files are shared.

## First start: the Setup Wizard

On the first start a Setup Wizard opens before any network is contacted.

* **Language:** the first page has a language list, set to your system's language when OctoMX has
  it (else English). Choosing another one opens the wizard again in that language and keeps what
  you entered so far.
* **One click:** leave "Recommended settings (everything on)" selected on the first page and
  click **Finish**. All networks are switched on, ports are mapped on your router with UPnP /
  NAT-PMP, and magnet:, ed2k:// links and .torrent files open in OctoMX. Settings, Miscellaneous,
  Links and Files shows which program opens each of them now; on Windows 10 and 11 and on macOS
  only you can take a type from another program, and that page says where. On Windows, checking
  the box of such a type opens Windows Settings at the right page and says what to click there; the
  box is ticked by itself when you come back to OctoMX.
* **Step by step:** click **Next** to set your screen name, connection type, the incoming TCP
  and UDP ports (each with a "test" button that checks whether this computer can listen on it),
  the incoming folder and shared folders, and which networks to use.

The wizard can be opened again later from the settings. Nothing is shared until you add shared
folders, except that completed downloads are shared by default (this can be turned off).

**Problem reports (privacy):** OctoMX never sends a report by itself. After a crash the next start
offers one, and Help > Problem Report... opens it at any time: you see the whole text, change or
delete what you like, and copy or save it or paste it on the project page yourself. It holds the
version, the system, the states of the networks, the names of changed settings and, after a crash,
where in the program it happened; log lines only if you tick them, and in them every value that
came from you or from other users (file names, folders, addresses, user names, searches, links) is
replaced.

**Updates (privacy):** once a day (at start, or later while it runs; a check that got no answer again after 5 minutes, 30 minutes, then every 2 hours, at least an hour after GitHub's limit), OctoMX asks GitHub (`api.github.com`, the
project's latest release) whether a newer version exists; nothing else is sent (no id, no
settings, no cookies, only the `OctoMX/<version>` user agent). A newer release is then
downloaded in the background from GitHub's download hosts (`github.com` and the
`*.githubusercontent.com` addresses it forwards to, https only, through your proxy if one is set):
first the checksum list `SHA256SUMS` and its signature, and only when the signature matches the
OctoMX release key built into the program, the package for your system, whose SHA-256 must match
the signed list. Nothing is installed without that check, and nothing is installed while you work:
a box asks whether to restart now or install when you close OctoMX. Only the program's own files
(listed in `MANIFEST.txt`) are replaced; `portable.txt`, the profile, downloads and anything else
in the folder stay as they are, and the old files are kept until the next start. A copy in a
folder OctoMX cannot write to (for example Program Files) or one from another source (a
distribution package, a self-built one) is never changed: it only offers the download page. Choose
how in Settings ▸ Miscellaneous ▸ System Integration ▸ Updates: install automatically (default),
ask before downloading, only tell me, or do not check automatically; Help ▸ Check for Updates... asks
at any time.

## Networks

Each network can be switched on and off on the Networks page and in the settings.

| network | what it does |
|---|---|
| **OctoMX** (own peer network) | OctoMX clients find each other (DHT rendezvous on the internet, mDNS on the LAN) for the social features of the classic WinMX-style interface: chat rooms, private messages, browsing a user's files, whois, hotlist presence, keyword search, direct file transfer between OctoMX users, and a shared registry of "hash links" that tells which BitTorrent / eD2k / SHA-1 hashes belong to the same file. Built on librats. |
| **BitTorrent** | Torrents and magnet links through libtorrent, with DHT, trackers, local peer discovery and web seeds. A torrent download can also get pieces from the other networks when the same file is known there. |
| **eD2k** | Connects to one eD2k server for search and sources: the one you choose (Connect on its row; when it fails, the row says why), else one with many users, since a server knows only the files offered to it. Downloads from and uploads to eMule/aMule-compatible clients. |
| **Kad** | The eMule Kademlia DHT: serverless keyword search and source finding for eD2k files. |
| **Gnutella** | A Gnutella 0.6 leaf: connects to ultrapeers, searches, downloads, serves files and browses a user's files, over TLS when the other side can. |
| **Soulseek** | Searches, downloads, uploads, remote queue positions, browsing a user's files and private messages. It needs a user name and a password of your choice (Settings, Soulseek) and does nothing before. Soulseek knows no file hashes: a file only found there comes from one user, and where another network knows a hash every part of a Soulseek copy is checked against it. Others see your files as `OctoMX\<shared folder's name>\<folders below it>\<file>`, never the part of the path above the shared folder. |
| **ed3k** (preview) | A new serverless network by eMule developers over encrypted QUIC: searches, downloads (every 256 KB block checked before it is used) and serves files. On by default since 6.02. It is a preview: its specification is a draft and can still change, so OctoMX may need an update to stay connected. It finds its first nodes by itself (a node list built into OctoMX, eD2k users who also run ed3k); see "ed3k" below. |
| **HTTP** | Downloads from http(s):// links and from web mirrors found by the other networks, in parallel ranges. |
| **Web** | Searches public torrent index sites and the Internet Archive over HTTPS (search only; the results are downloaded through BitTorrent / HTTP). |
| **Rats** | The rats-search P2P torrent search network (search only). |

### ed3k

ed3k is a preview: on by default since 6.02, its specification still a draft. With nothing to do on your
part it looks for its first nodes, in this order: the nodes it knew at the last run, the `ed3k:node`
links in Settings > ed3k, eD2k users whose user hash shows they also run ed3k (dialled over ed3k while
it knows fewer than 10 nodes, at most one a second, each address once in 10 minutes), and the node list
built into OctoMX (the one eMuleQt publishes, refreshed for each release; its signature is checked, its
age is not). Until a node answers, the Networks row says "Looking for nodes..." and the Connection Test
says why; the other networks are not affected.

* **ed3k:node links** you paste or open join your first nodes. **ed3k:nodes links** name a web address
  that serves signed node lists: OctoMX asks you first, showing the host, and only a source you accepted
  is ever used. It is fetched over HTTPS only while ed3k knows fewer than 10 nodes, at most every 6 hours,
  through the same proxy or adapter as the program's other web requests and never while I2P only is
  chosen. The request carries the program's user agent (`OctoMX/<version>`) and nothing else about you:
  no cookie, no referrer, no ed3k node ID; the host sees your address (or the proxy's), as any web site
  would. A list must be signed by the key in the link and be at most 30 days old; at most 32 KB, 30
  seconds, 3 redirects on the same host. Remove a source in Settings > ed3k.
* **A node list file** (`.ed3knod`) is imported on the Networks page (Import .MET...).
* **Port:** UDP, by default the same number as the eD2k TCP port (eD2k users who also run ed3k look for
  you there), unless another network of the profile is set to use that UDP number: then 4680, else any
  free one. Mapped by UPnP / NAT-PMP with the other ports, shown in the Connection Test.
* **Off** while a proxy is set (ed3k is UDP only) and while "Only over I2P" is chosen for new torrents or
  for the OctoMX network (ed3k is an open network and would show your address); the Networks row and the
  Connection Test say why, and it starts again when the choice is taken back.
* **Your shared files** are read once more, for their ed3k hash (BLAKE3), after the library's own
  hashing and with its rules (Settings > Library > Hashing: pause, speed limit, slower while downloads
  run): one file at a time, at the lowest CPU and disk priority, without filling the disk cache; a
  restart goes on with the files not read yet. Each file is offered on ed3k as soon as it is read. The
  Shared Files page shows no progress bar for it; a file not read yet shows ed3k as waiting in its
  `Published` column. Measured on a SATA SSD: 150 MB/s (68 MB/s while downloads
  run), so about 1 hour for 500 GB (2 hours while downloading); a hard disk takes longer.
* **Publishing** your shared files on ed3k (measured with 5,000 files in a closed test network of 40
  nodes): a source record for each file, about 3 MB in all, renewed every 4 hours;
  a keyword record for each word of the file names (about 9,000 for 5,000 files), one a second, so the
  first time takes about 2.5 hours and about 70 MB, again every 22 hours (every 7 days from 20 December
  2026). In the long run about 4 MB an hour (about 1.3 MB an hour from 20 December 2026), to ed3k nodes
  anywhere in the network. Since 6.11 OctoMX remembers what it has published (`publish.dat` in the
  `ed3k` folder of the profile): after a restart it stores again only what has ended or what names
  another address (1,000 files: 0.12 MB instead of 25 MB). Files never published before are spread
  20 seconds a file, over at most 4 hours (25 files: about 8 minutes); source records go before
  keywords.
* **Router** (Settings > ed3k, on): only while others can reach you from outside, you carry part of the
  network (part of its search index, connection requests for users behind routers, port tests), within
  limits on memory, disk and upload.
* **Your eD2k user hash:** a profile made with 6.02 or later takes one derived from its ed3k node, so eD2k users
  who also run ed3k reach it over ed3k. A profile made before keeps its hash and the credits other eD2k
  users keep for it.

## Transfers

* **Add Torrent... and Add Link...** start the Transfers page's first button row; every menu of the
  download list has the same entries (`Open Torrent File...`, `Paste Link...`). On a narrow window
  the button rows break into more lines instead of cutting their texts.
* **The Network column** is never empty. A download names the networks its sources are on (`None
  yet` before any is found); a finished one names the networks that offer the file now (`Not
  shared` when none does). A torrent over I2P says `BT+I2P` or `I2P`. The tool tip spells it out.
* **Rename... (F2)** gives a download, a finished file or a torrent (downloading or seeding, also a
  file or folder inside it, from `Select Files...`) another name. A name Windows would not take is
  repaired and shown before it is used, on every system; a name that is taken is never
  overwritten. The networks keep the original: a torrent keeps its info-hash, its magnet link keeps
  the torrent's own name, and searches for more sources use the old name. Not possible while a
  download is finishing, being verified, moved or streamed.
* **Torrents of several files:** when a file in Search or Transfers is part of a torrent of several
  files, its tool tip names the torrent (`Part of the torrent: <name>, <n> files, <size>`), in Search its
  Network column says `BT (in torrent)`, and `Other Files Of This Torrent...` (Search and Transfers)
  opens `Select Files` with the torrent's files. When a file of the torrent is already in the
  download list, the files you tick, or the whole torrent asked for later, join that download: one
  row for the torrent, and what it has stays and is not downloaded again. In `Select Files`, OK
  stays disabled while no file is ticked.
* **More files of a finished torrent:** `Select Files...` on the finished row in Transfers, or
  `Other Files Of This Torrent...` in Shared Files on a file or folder that came from a torrent:
  tick more files and they are downloaded into the same folder. Complete files you untick stay on
  the disk and shared, unless you tick the box that deletes them.
* **Deleting is permanent** (since 6.11): OctoMX no longer uses the Recycle Bin or the trash, on any
  system. Removing a download with its files, `Restart Download...`, and `Delete File...` and `Delete
  Folder...` in Shared Files ask first and say what goes and how much space it takes (`... are deleted
  permanently and cannot be brought back.`); Cancel is the default button, also when you chose "Delete
  the file too" in the settings. Of a download only what it made goes, file by file, each only while
  it is still the file OctoMX looked at; a file you put into its folder stays, and so does the folder. On
  Windows a file another program holds open is tried again for about 4 minutes and once more at the
  next start, and is not shared meanwhile; files OctoMX leaves alone are named in a box.
* **Verify File** checks a few files at a time: at most 2 at once and one per disk, the others
  say `Completed, waiting to verify`. A verification that was waiting when OctoMX closed runs after
  the next start.
* **Preview** plays what is on the disk of a file that is still downloading with your preview
  player; `Download In Sequential Order` and `Download First And Last Pieces First` help with that.
* **Torrents of several files, chosen first:** a torrent of several files started in the window
  (Search, Add Link..., a link opened or pasted) first fetches only its list of files and shows it;
  nothing is downloaded until you choose the files and click OK. Settings > File Transfers > Downloads >
  `Ask which files of a torrent of several files to download` (on by default); off, every file is
  downloaded at once and you can untick files later with `Select Files...`. Downloads started
  through the local API do not ask.
* **Limits:** download and upload limits for the whole program (Settings > Bandwidth Throttle, the
  Bandwidth page, the tray menu) and a weekly schedule with other limits (Settings > Bandwidth
  Schedule).

## Shared Files

* **Where a file is published:** the Published column and Where Is This Shared? (right-click) say for
  each network whether others can find the file, or why it waits or is left out.
* **Networks per folder** (since 6.11): right-click a folder and choose `Networks`: one check box for
  each network that is on in Settings. Untick one and the files of that folder are no longer offered
  there: their uploads on that network end at once, and requests are refused. Others may still see the
  files for a while (an eD2k server's list, records that Kad and ed3k nodes keep, results already
  sent), but cannot get them. Sub folders follow the folder above unless you set them on their own.
  eD2k and Kad are one switch, because they send files the same way. The folder's path then names the
  networks it is not on (`<folder> (not on BitTorrent, Soulseek)`), and the Published column says it for
  each of its files. The same file in another folder that is on is still offered from there.
* **BitTorrent follows the switch:** a finished torrent with a file in a folder switched off for
  BitTorrent stops seeding, with all its files (its uploads end, the tracker is told), and its row says
  why. Switched on again, it seeds again. A torrent that is still downloading goes on.
* **A removed torrent goes on seeding** (since 6.11): remove a finished torrent from Transfers and keep
  its files, and it goes on seeding with the torrent you downloaded, for as long as all of its files are
  shared. It has no row then; the Published column of its files says `seeding with the torrent it came
  from (its row was removed from Transfers)`. Unshare one of its files and the whole torrent stops, and
  the Published column of the others names that file; share it again and the torrent seeds again. When
  a file of it is deleted or changed, the torrent ends. The seeding limits apply to it as before. A
  torrent with a file that was not shared when you removed it ends with its row, and the Published
  column says which file. Add the same torrent again and it has its row back, without downloading
  anything again.
* **A choice stays with its folder:** it moves along when the folder is renamed or moved within your
  shared folders, and it is kept while the folder's drive is not connected. When the folder is deleted,
  its choice goes and the status bar says so. Removing a shared folder from Shared Files (or in
  Settings, or in the Setup Wizard) asks first when that forgets networks you switched off or files you
  un-shared in it.
* **One file, two folders:** when one copy leaves the shared files, the other is still found by its
  hash at once (before 6.11 only after a restart).
* **Shared files as torrents** (`Also seed shared library files as torrents`, off by default): a file
  that its own torrent seeds in Transfers gets no second torrent made by OctoMX (6.10 made one), and a
  file of a private torrent gets none either, also after its download was removed from the list with
  its files kept.
* **Deleting:** `Delete File...` and `Delete Folder...` delete permanently, after a question (see
  Transfers). A folder is deleted file by file, only the files the list shows; links, junctions and
  other drives inside it are never entered, and a folder that still holds other files stays.

## Languages

OctoMX speaks English, Italian, Spanish, French, German, Brazilian Portuguese and Russian. Choose
in the Setup Wizard or in Settings > Appearance > Language; "System language", the default, takes
your system's language when OctoMX has it, else English. A change takes effect after a restart:
OctoMX asks whether to restart now or later. The tool tip of the language list tells the state of
each translation (for example a machine translation that waits for a review by a person).

`octomx --language <code>` (for example `--language it`) shows one run in a language without
changing the setting. Numbers, dates and times follow your system's regional format, and a
sentence with a number takes the plural forms of the language (Russian has three). The log, the
problem report and the local API stay in English, so that every report can be read; names of
networks and of files are never translated.

Translations are made by volunteers. [docs/TRANSLATING.md](docs/TRANSLATING.md) says how to
translate a new language or review one, and Settings > Appearance > Load Language From File...
tries your own file in the program.

## Themes

A theme changes the look of every OctoMX window: the colours of the windows, lists, chat rooms and
graphs, the shape of buttons, fields, tabs and menus, the fonts, the icons, pictures behind a few
parts of the main window and the alert sounds. The layout of the windows stays the classic one.

* **Built in:** `Classic` (the look OctoMX always had, the default for every new and every updated
  copy), `Classic Light` (the same with white lists), `Modern Dark` and `Modern Light` (flat
  controls with round corners and the system's own font). `Follow system` picks Classic or
  Classic Light by the light or dark setting of your system.
* **Choose** in Settings > Appearance (`Theme:`) or on its page Themes, or from the tray icon's
  menu (`Theme`); the new look is used at once. Colours and fonts you set yourself stay through
  every theme change.
* **Install** a theme someone gave you: double-click the `.octotheme` file, drop it on the window,
  or Settings > Appearance > Themes > `Install From File...`. OctoMX shows its name, author and a
  preview first and asks; a theme from someone else asks `Keep This Theme?` once it is shown and
  goes back to your theme after 15 seconds without an answer.
* **Make your own:** `Export Current Look As Theme...` saves what you see now as a theme file. A
  theme is a zip file with a text file `theme.ini` and, if wanted, PNG pictures and WAV sounds:
  data only, no program code and no font files. Every theme is checked before it is shown, and
  names and texts in it are shown as plain text.
* **If a theme makes OctoMX hard to use:** tray icon > `Theme` > `Classic`, or start once with
  `octomx --theme classic`.

How to make a theme, every key of `theme.ini` and the checks: [docs/THEMES.md](docs/THEMES.md).

## Local API: streaming and downloads (for players and other programs)

OctoMX can serve another program: it searches every network, picks a result and gets a link that any
video player opens (mpv, VLC, ffplay, a browser). OctoMX then fetches only what the player reads, when
it reads it (the beginning, the index at the end, sequentially with a buffer ahead, any place after a
skip), from every network that has the file, and deletes the cache afterwards. **It is off by
default**: switch it on in Settings, Other Networks, Local API, where the access token is shown.
It listens on this computer only unless you allow your home network. The three calls:

    curl -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
         -d '{"text": "big buck bunny", "type": "video"}' http://127.0.0.1:17580/api/v1/searches
    curl -H "Authorization: Bearer $TOKEN" http://127.0.0.1:17580/api/v1/searches/1
    curl -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
         -d '{"search": 1, "result": "<key>", "file": 1}' http://127.0.0.1:17580/api/v1/streams

The last answer has the `url` for the player. The same API **downloads files of any type** (from a
search result or a magnet / ed2k / http link) into the incoming folder, lists every download of the
Transfers window with its state, speed, sources and peers, and pauses, resumes, changes, renames or removes
them; deleting their files (permanently) needs its own switch, "Programs may delete downloaded files" (off):

    curl -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
         -d '{"search": 1, "result": "<key>"}' http://127.0.0.1:17580/api/v1/downloads
    curl -H "Authorization: Bearer $TOKEN" http://127.0.0.1:17580/api/v1/downloads

Every call, the status of a stream and of a download and the safety rules are in
[docs/API.md](docs/API.md).

Streaming works with every network, like a download. For a smooth stream:

* **Pick a result by its `seeds`.** A torrent with many seeds starts in seconds and a skip takes a few
  seconds (measured with the open film Big Buck Bunny, about 350 seeds: first picture data usually
  after 3 to 10 seconds, a skip usually 1 to 6 seconds). A torrent with one seed took one to three
  minutes per skip.
* **A file that only eD2k / Kad have is not practical to stream:** those sources keep a requester
  in a queue for minutes. A stream uses every network that has the file, like a download, but only
  BitTorrent was seen to carry one at playing speed.
* **The file list of a torrent is often not known before it starts.** Selecting such a result answers
  `409 files_unknown` the first time; selecting it again streams its largest audio or video file. The
  stream's status has the name and type of the file that is streamed.
* Only audio and video files are streamed, nothing is converted, and a stream that is being played
  keeps what it fetched until it ends. A stream nobody reads for 4 hours (a setting) ends and its
  cache is deleted. Since 6.11 OctoMX deletes stream caches and previews only in folders it can show it
  made itself; a folder named `Streams` or `Preview` that you made in the incomplete folder stays as it
  is (from 5.7 to 6.10 such folders were emptied).

## Where your data lives (profile)

Everything the program remembers is in one profile folder: settings (`settings.json`), the
database (`octomx.db`, SQLite: transfers, library, hotlist, history ...), per-network state, the
part files of unfinished downloads, the installed themes (`themes/`) and the log (`logs/octomx.log`).

* Windows: `%APPDATA%\OctoMX`
* Linux: `~/.local/share/OctoMX`
* macOS: `~/Library/Application Support/OctoMX`
* `--profile <dir>` uses any other folder, for example for a second identity or for tests.
* A file named `portable.txt` next to the executable makes it use `profile/` next to the
  executable (a portable install); on macOS both go next to `OctoMX.app`.

Completed downloads go to `Downloads/OctoMX` in your home folder unless you choose another
folder in the wizard or the settings.

Since 6.11 OctoMX removes what it stored about things that are gone (sources of finished downloads,
hashes of files no longer shared, and the rest listed under "Updating from 6.10"), in the background,
at most once an hour and only after the library has looked through every shared folder. What belongs
to a shared folder whose drive is not connected stays; any other missing file keeps its data for 90
days.

## Ports, firewall and UPnP

Defaults (all changeable in the settings or in the wizard):

| network | port |
|---|---|
| OctoMX network | TCP 6699, UDP 6257 |
| BitTorrent | TCP + UDP 6881 |
| eD2k | TCP 4662, UDP 4672 |
| Kad | UDP 4672 (shared with eD2k) |
| Gnutella | TCP + UDP 6346 |
| Soulseek | TCP 2234, TCP 2235 (obfuscated) |
| ed3k (preview) | UDP, the same number as the eD2k TCP port (4662) |
| rats-search | 4444, plus a random UDP port for its DHT |

Downloading and searching work without any open port. To be reachable by others (High ID on
eD2k, not "firewalled" on Kad and Gnutella, faster BitTorrent), the ports must be reachable from
the internet: either leave **UPnP / NAT-PMP** on (the default; your router must support it),
or forward the ports on your router yourself and allow them in your firewall (Windows Firewall,
ufw, firewalld). The Gnutella module does not map its port itself.

When a port is closed, the Networks page says so on the network's line ("firewalled", or "firewalled
(UDP open)" when only its UDP port can be reached), and its tool tip says how others can still get
your files on that network. The Connection Test's summary says the same, with the networks through
which others can hardly get your shared files.

### I2P (optional, off by default)

I2P hides your address from the people you exchange data with. Switch it on in Settings > I2P; OctoMX
then runs an I2P router (i2pd) beside itself, or uses one you run. In short: **torrents work fully over
I2P; OctoMX over I2P is chat only.**

* **Torrents.** Downloading and sharing work fully. Each torrent is *Normal*, *Also over I2P* (more sources, hides nothing) or *Only over
  I2P*: the metadata, the trackers and every peer are reached through I2P, nothing else is used for the
  file and nobody else hears of it. When I2P is not there the torrent waits. Only a torrent that has
  not run normally can be changed to *Only* (else start it again as I2P only); changed back, its users see
  your address and can tie it to your other *Only* torrents. A change waits 10 to 30 minutes. A new *Only*
  download whose files are in its folder already stops and says so: they did not come over I2P.
* **The OctoMX peer network: chat only.** *Only over I2P* is another identity with a name of its own, so
  others see a new user; it has rooms and private messages, and no searches, no shared files, no
  downloads, no browsing (each identity rejoins only its own rooms). *Also over I2P* keeps your
  usual identity, reachable over I2P too, and hides nothing. A change to or from *Only* waits 15 to 60 minutes, so the two users are not seen to follow each
  other. Finding others through public trackers inside I2P is a separate choice, off by default.
* **Tunnels.** Settings > I2P > I2P Tunnels sets the tunnels of your I2P addresses: the length of
  the inbound and of the outbound tunnels (0 to 7 hops) and how many there are of each (1 to 16);
  3 and 3 by default, as before. More hops hide more and cost speed; 0 hops means that direction
  is not hidden, and the page says so. A change opens the I2P sessions of the torrents and of the
  OctoMX network again, so their I2P connections drop for a minute or two.

What it does not do: it is slow. It does not hide your searches or the other networks, which work as
always; only ed3k is off while *Only over I2P* is chosen for new torrents or for the OctoMX network. Your internet provider sees that you use I2P, and the first start fetches a list of routers from a
public I2P server.

### Proxy and VPN adapter

Settings > Internet Connection applies to the whole program, and it fails closed:

* **Proxy** (SOCKS5 or HTTP): BitTorrent, eD2k, Gnutella, Soulseek, HTTP downloads, the web indexes and the
  update check go through it. What cannot go through a proxy does not run while one is set and
  says so on the Networks page: Kad, ed3k, the OctoMX network, rats-search, the UDP parts of eD2k and
  Gnutella, listening for incoming connections and port mapping. Nothing connects directly.
  BitTorrent's DHT, uTP and UDP trackers work only through a SOCKS5 proxy that relays UDP.
* **Network adapter** (Connection Options, for example a VPN adapter): every network keeps to that
  adapter. When it disappears (VPN down), every network stops within about two seconds and
  starts again by itself when the adapter is back; nothing falls back to another adapter. The
  OctoMX network and rats-search run with a chosen adapter only while the system's internet
  route goes through it. Name lookups use the system's DNS.

Both were tested on Linux with local proxies, a second local address and a network namespace,
not yet with a commercial VPN or a public proxy: check your own setup with an address test.

## Command line

```
octomx [--profile <dir>] [--minimized] [--no-wizard]
       [--page <networks|shared|chat|search|hotlist|transfers|bandwidth>]
       [--demo | --demo-frozen] [--size WxH]
       [--screenshot <out.png>] [--screenshot-delay <ms>] [--script <file>]
       [--export-icons <dir>] [--language <code>] [--theme <id|file>]
       [--help] [--version]
       [<magnet:...|ed2k://...|http(s)://...|file.torrent> ...]
```

* `--profile <dir>`: use this profile folder (see above).
* `--minimized`: start in the tray / minimized.
* `--no-wizard`: do not show the Setup Wizard on the first start.
* `--page <name>`: open this page.
* links / .torrent files: start these downloads. If OctoMX is already running with the same
  profile, they are handed to the running instance.
* `--demo`: show canned sample data without any network access (`--demo-frozen`: the same
  without time-based changes, for reproducible screenshots).
* `--size`, `--screenshot`, `--screenshot-delay`, `--script`: UI automation used by the tests
  and screenshot tools (see `src/ui/script_driver.h` for the script verbs).
* `--export-icons <dir>`: write the application icon as PNG/ICO files.
* `--language <code>`: the interface language of this run (`en`, `it`, `es`, `fr`, `de`, `pt_BR`,
  `ru` or `system`); the setting is not changed.
* `--theme <id|file>`: use a theme: `classic` (chosen and kept, see Themes), or an `.octotheme`
  file or theme folder to try for this run without installing it.

## Known limitations

Plainly, from the status reports of the people who built it:

* **Windows:** developed and tested automatically under Wine 10 on Linux, and used on real
  Windows 11 PCs by the maintainer. Reports from other Windows 10 and 11 machines are welcome.
* **Firewalled on eD2k and Kad** (a LowID: no port reachable from the internet). What you can do:
  search, and download from users who can be reached. Users who can be reached (HighID) can
  download from you too: their request comes through the eD2k server or through your Kad buddy,
  and OctoMX connects back to them. What you cannot do: exchange files with another firewalled
  user (eD2k and Kad have no way for two LowIDs to connect). Your files are offered to the one
  eD2k server you are connected to; eMule users on another server find them only with a global
  server search, so OctoMX prefers servers with many users (a server you choose yourself is kept).
  On Kad a firewalled user's files are published only once a buddy is found, as in eMule, and
  buddies are scarce: in one test of 3 hours none was found. The Kad line on the Networks page says
  whether your files are published. With the ports open (UPnP / NAT-PMP, or forwarded by hand) you
  have a HighID and everybody can reach you.
* **Serving files to real remote peers:** development happened behind NAT, so uploads on eD2k,
  Kad and Gnutella were tested between our own programs and against test servers; no upload to a
  real remote eD2k client and no remote Gnutella download from us were observed.
* **eD2k / Kad:** no secure identification / credits, no server UDP obfuscation, no Kad notes;
  partial files are not published to Kad. AICH recovery works both ways: eMule clients get the
  recovery data of a part of a file OctoMX shares, and a bad part of an OctoMX download with a
  trusted AICH root costs only its bad 180 KB blocks (without a trusted root, or when no eD2k
  source gives recovery data the root proves, the whole 9.28 MB part again, as before).
* **Gnutella:** no out-of-band results / GUESS, no IPv6, no Mojito DHT.
* **Soulseek:** no chat rooms, no wish list of your own, no children in the distributed search (OctoMX
  is a leaf there); only tested between our own programs and a server of our own.
* **ed3k (preview):** IPv4 only; partly downloaded files are not served to others; none of the
  specification's optional extensions (chat, rooms, credits, markets, proxies); no LAN discovery. A peer
  reachable over both eD2k and ed3k is still used over both (the specification wants ed3k only). An eD2k
  user hash made before 6.02 stays as it is (it holds the credits other users keep for you), so eD2k
  users who also run ed3k cannot find such a profile through it; a profile made with 6.02 or later can be found.
  When the sources of an ed3k download agree on another size than its link, it tries that size for up
  to 4 minutes, once (sources of other networks wait meanwhile); going back to the link's size deletes
  what came under the other size, and a link that is wrong is not always corrected. A few hosts spread
  over a few networks can keep the keyword searches of one ed3k node busy for a minute. A download saved
  while a size is on trial and opened by 6.01 or older keeps the size on trial.
* **HTTP:** FTP is not supported. **Proxy:** SOCKS4 is not supported; see "Proxy and VPN adapter"
  for what is switched off while a proxy is set.
* **OctoMX network:** two OctoMX users behind the same home router cannot connect to each other
  over the internet (no NAT hairpinning; on the same LAN they find each other through mDNS);
  chat rooms have no moderators; it is designed for a small network.
* **Web index sites** change domains and block clients from time to time; a broken site needs a
  `providers.json` update.
* **Downloads:** a torrent whose metadata never arrives does not fall back to the other networks.
* **Torrents of several files:** when a file you chose shares its last piece with a file you did
  not choose, and only BitTorrent has that other file, your file stays a few KB short until a
  BitTorrent peer is there (no other network can give those bytes). What a download wrote of files
  you unticked is deleted a few seconds after you untick them (since 6.11; for private torrents, and
  while the torrent is checked, moved, renamed or played, when the download is complete), where its content proves that it is the torrent's
  own (the hashes of the pieces it holds, the parts of pieces libtorrent wrote, nothing else in
  it), that no other program uses it, and (since 6.11) that nothing but the download wrote to it
  (its change time shows it: a file you copied over it stays). The parts of pieces count only for a
  file libtorrent made itself: it was not on the disk when the download began and it is still the
  same file (not replaced or copied over). A file that holds bytes of a piece that failed its check stays on the
  disk and is never shared. Now and then a piece arrives in the very moment the file is taken out:
  OctoMX does not know it then, and keeps the file on the disk to be safe; you can delete it by
  hand. Torrents started with 6.10 have no such record: a file of theirs with
  a piece received only in part stays. The unticked files of torrents downloaded with 6.02 or older
  stay too, and under Windows all of them on a network drive.
* **A torrent and files already on the disk:** a file in the folder with the name of a torrent's
  file and exactly the same size is taken as that file's data, checked and rewritten where it
  differs, as BitTorrent programs do, also when OctoMX knows it as another torrent's complete file
  or as a finished download (that one is not checked again; the log names both). A file of that
  name that OctoMX does not know, of any size, is taken as the torrent's data too. A file another
  program puts there later cannot be protected. The same holds for a move that closing OctoMX cut
  short: when its old folder was deleted before the next start, a file of yours with the same name
  and size at the new place is taken as the torrent's data and can be written over.
* **Streaming API:** tested with ffprobe and ffmpeg as the player, not with mpv or VLC. eD2k parts
  and plain web links are played as they arrive and checked afterwards (the status counts those
  bytes). With "Allow other devices on my network" the traffic in your network is plain HTTP.
* **User interface:** a few WinMX 3.53 features are missing or simplified: the "Manually
  Resume" file dialog, hotlist display templates, binary server.met / nodes.dat import, live font
  changes, floating single chat rooms. "Shutdown when transfers stop" was only
  exercised in test mode.
* **Languages:** a change takes effect after a restart, not at once. The log, the problem report and
  the local API stay in English. The tool tip of the language list says whether a person has
  reviewed a translation yet.
* **Themes:** a theme cannot change the layout of the windows or the program's own icon, and font
  files in a theme are not used (only fonts installed on the computer).
* **Linux bundle:** X11 only (XWayland on Wayland desktops); needs a 2023-or-newer distribution
  (glibc 2.38).

## Building from source

On an x86_64 Linux host with GCC ≥ 13, CMake ≥ 3.21, Ninja, git, curl, Python 3 (venv) and
perl (full list: `docs/BUILDING.md`), from the checkout root, it may live anywhere; every
toolchain, cache and temporary file stays inside it:

```bash
source toolchain/env.sh                       # in every shell
tools/install-toolchain.sh                    # Qt 6.12.1 (Linux + win64_llvm_mingw), llvm-mingw, wine prefix
tools/build-third-party.sh                    # static zlib, OpenSSL 3.5, Boost 1.92, libtorrent 2.1.3 + librats
tools/build-i2pd.sh                           # the I2P router (i2pd 3.0.0), needed for a release only
tools/configure-linux.sh build/my-linux && ninja -C build/my-linux -j8      # native Linux build
tools/configure-win.sh   build/my-win   && ninja -C build/my-win   -j8      # Windows cross build
ctest --test-dir build/my-linux                                           # unit tests (offline)
tools/package-win.sh build/my-win dist/my-win  # dev package of the Windows build (runs under wine)
tools/release.sh                              # the release: both packages, verified (docs/RELEASE.md)
```

Every download is pinned (versions, SHA-256, librats commit). Windows is only cross-compiled
from Linux; there is no native Windows build setup.

### Default web search sites

The Web network searches the index sites defined in `src/net/web/providers/providers.json`.
Which of them are switched **on by default** is decided in one place, the `"defaults"` object
at the top of that file, selected at build time:

```bash
tools/configure-linux.sh build/x                                        # standard: all sites on (default)
tools/configure-linux.sh build/x -DMX_WEB_DEFAULT_PROFILE=conservative  # only Internet Archive + linuxtracker on
```

With `conservative` the other sites are still present but start disabled; users can switch any
site on or off on the Networks page. Details: `src/net/web/README.md`.

More: `docs/BUILDING.md` (build in detail), `docs/ARCHITECTURE.md` (modules and interfaces),
`third_party/BUILD.md` (dependencies), `docs/RELEASE.md` (how the release is produced and
checked), `CONTRIBUTING.md`.

## Legal

* **Independent project.** OctoMX is an independent open-source program. It is not
  affiliated with, endorsed by or derived from the original WinMX or its makers (Frontcode
  Technologies), and contains none of its code; WinMX is named only to describe the style of the
  interface. It contains no icons or other artwork of the original program either; the icons are drawn in code, and screenshots of the original are not part of this
  repository (`reference/README.md`).
* **Licence.** GPL-3.0-or-later, see `LICENSE`. Some files contain code adapted from eMule
  (GPL-2.0-or-later); they are listed with credits in `NOTICE`. The binary packages include the
  licences of all bundled third-party components and say where to get the source (`SOURCE.txt`).
* **No warranty.** The program is provided "as is", without any warranty (GPL sections 15-16).
* **Purpose.** This project was not created to promote piracy, the exchange of illegal content
  or the infringement of copyright. Like many other peer-to-peer programs, it is a
  general-purpose tool for exchanging legal content across several networks.
* **Your responsibility.** You alone are responsible for what you share, search for and
  download, and for complying with copyright and other laws where you live. Only share and
  download content you have the right to.
* **No responsibility for content.** The authors and contributors do not host, index, control,
  check or endorse any content available through the networks, and are not responsible for the
  content exchanged with the program or for how it is used. The bundled web search sites and
  the networks themselves are third-party services that are not controlled by this project.


# How the OctoMX release is produced and verified

One command (from the checkout root; it also works from any directory with its full path):

```bash
tools/release.sh          # ~10 min: 2 fresh builds, 2 packages, 2 verifications
```

Exit status 0 means every build, packaging and verification step passed. Evidence:
`build/release/summary.txt` (short) and `build/release/*.log` (everything). Options:
`--reuse` (incremental rebuild of the existing release trees instead of wiping them),
`--no-verify`, `--skip-linux`, `--skip-win`, `--xvnc N` (X display for wine; default the first
free of :91-:99, started and stopped by the script).

## What it does

| step | script | output |
|---|---|---|
| version | `project(OctoMX VERSION x.y.z)` in `CMakeLists.txt` | names from `tools/release/mxversion.py` (see "Version names" below) |
| translations [lang-1] | `tools/lang/check_all.sh` (a small Linux tree builds `mx_langdump` for it) | `build/release/translations.log`; fails while a shipped language is incomplete or stale; a source without the languages (`--src` of a 5.x) has nothing to check [pkg-1c] |
| Linux build | `tools/configure-linux.sh build/release-linux` | `build/release/linux.{cmake,build}.log` |
| Windows build | `tools/configure-win.sh build/release-win` | `build/release/win.{cmake,build}.log` |
| Linux package | `tools/release/pack-linux.sh` | `dist/OctoMX-<d>-linux-x86_64/`, `dist/OctoMX-<v>-linux-x86_64.tar.xz` |
| Debian package [pkg-1] | `tools/release/pack-deb.sh` | `dist/octomx_<v>_amd64.deb` from the same bundle |
| Windows package | `tools/release/pack-win.sh` | `dist/OctoMX-<d>-win64/`, `dist/OctoMX-<v>-win64.zip` |
| notices, READMEs | `tools/release/notices.sh` (+ `qt_notices.py`) | `LICENSE.txt` (GPL-3.0), `SOURCE.txt` (source offer), `THIRD-PARTY-NOTICES.txt`, `licenses/`, `README.txt` in each package |
| manifests [upd-1] | `tools/release/manifest.sh` | `MANIFEST.txt` in each package (sha256, size, path of every file) |
| checksums | | `dist/SHA256SUMS` |
| release assets [ver-1] | `tools/release/check-assets.py` | exactly one asset per platform of the 5.x pattern, with the folder a 5.x installs |
| signature [upd-1] | `tools/release/sign.sh` | `dist/SHA256SUMS.sig` (Ed25519, the release key) |
| Linux check | `tools/release/verify-linux.sh` | `build/release/verify-linux.log`, `build/release/verify-linux/` |
| Windows check | `tools/release/verify-win.sh` | `build/release/verify-win.log`, `build/release/verify-win/` |

### Version names [ver-1]

One rule, computed by CMake for the program (`MX_VERSION_SHOWN` in `CMakeLists.txt`, the macro
`MX_VERSION_STRING`) and by `tools/release/mxversion.py` for the scripts (ctest
`mxversion_matches_cmake` holds the two together; `displayVersion()` shows any other version the same
way):

| | 6.0.0 | 6.0.1 | 6.1.0 | 6.12.0 | 5.15.0 |
|---|---|---|---|---|---|
| shown `<v>`: title bar, About, user agents, file names, website, release title | 6.00 | 6.00 | 6.01 | 6.12 | 5.15 |
| `.deb` version (`mxversion.py deb`) | 6.00 | 6.00.1 | 6.01 | 6.12 | 5.15 |
| folder `<d>` inside the Windows and Linux archives | 6.0 | 6.0 | 6.1 | 6.12 | 5.15 |
| git tag | v6.0.0 | v6.0.1 | v6.1.0 | v6.12.0 | v5.15.0 |

**The folder inside the archives keeps the plain numbers, in every release (a standing rule).** The
updater of every 5.x (5.2 to 5.15, the same code) finds the archive of its platform by the exact name
`OctoMX-<major>.<minor>-<platform>.<ext>` with plain numbers, and when there is none takes the first
asset matching `^OctoMX-[0-9.]+-<platform>\.(zip|tar\.xz)$` (v5.15.0
`src/api/update_download.cpp:80-88`, `src/api/update_install.cpp:645-651`); it then installs only an
archive that holds exactly one folder `OctoMX-<major>.<minor>-<platform>` with plain numbers
(v5.15.0 `src/api/update_install.cpp:637-643` and `:827-847`). So `OctoMX-6.00-win64.zip` holds
`OctoMX-6.0-win64/`, 6.1.0 is `OctoMX-6.01-win64.zip` holding `OctoMX-6.1-win64/`, 6.2.0
`OctoMX-6.02-win64.zip` holding `OctoMX-6.2-win64/` and 6.10.0 `OctoMX-6.10-win64.zip` holding
`OctoMX-6.10-win64/` (there is no 6.3.0 to 6.9.0: minors may be skipped, the updater compares numbers and asks
only for the newest release) [pkg-604]: a 5.x copy may update straight to any later
release. 6.00 and later accept both spellings of the folder
(`checkStagedTree()`), so the rule can only be dropped once no 5.x has to be served. Because the 5.x
takes the first matching asset, `tools/release.sh` checks (`tools/release/check-assets.py`, step
"release assets") that exactly one asset per platform matches that pattern and holds that folder with
the right `MANIFEST.txt`; the update e2e test runs it on package B too. The macOS zip holds the folder
named as the file (`OctoMX-6.00-macos-universal/`): no 5.x installs on macOS (v5.15.0
`src/ui/update_ui.cpp:577-583`). What 5.x shows of the new version ("OctoMX 6.0 is available") comes
from its own `displayVersion()` and cannot be changed. Users who unpack by hand get the folder
`OctoMX-6.0-...`: the release notes say so in one line.

dpkg compares the `.deb` versions digit group by digit group as numbers: 5.15 < 6.00 < 6.00.1 < 6.01 <
6.10 < 6.12 < 7.00, and 6.00 is equal to 6.0 (`dpkg --compare-versions` of dpkg 1.22.21). So a
version is always written one way (`mxversion.py deb`); the APT index holds the `Version:` field of the
package as written (`6.00`).

Build configuration (both trees, always configured from scratch unless `--reuse`):
`CMAKE_BUILD_TYPE=Release` with `-O2 -g -DNDEBUG`, `MX_BUILD_TESTS=OFF` (no Qt Test, no mxcli),
**`MX_TEST_HOOKS=OFF`** (the fault-injection hook `overlay/testCorruptUploads` is not compiled in),
all modules on (`MX_UI_ONLY=OFF`, empty `MX_SKIP_MODULES`). Linux adds
`CMAKE_BUILD_WITH_INSTALL_RPATH=ON`, `CMAKE_INSTALL_RPATH=$ORIGIN/../lib` (there is no patchelf
on the build host). Windows: `WIN32_EXECUTABLE` (no console window; `main.cpp` attaches to the
parent console when started from one), `src/app/res/octomx.rc` gives the icon and the version
resource.

Debug info is split off before packaging: `build/release/symbols/octomx.debug` and
`octomx.exe.debug` (`objcopy --only-keep-debug`); the shipped binaries are `strip --strip-all`ed
and carry a `.gnu_debuglink` to those files. Third-party DLLs / .so files get `--strip-debug`
(libc++.dll and libunwind.dll ship with DWARF otherwise). `tools/release.sh` copies the symbol
files to `dist/OctoMX-<v>-symbols/` (`tools/release/fetch-mac.sh` adds the macOS one): keep that
folder of every published release, they are not in the archives and are never uploaded.
`tools/crash-names.py <report.txt>` turns the stack of a user's problem report into function names
with them (it checks the build id, so the files of another build are never used).
After adding log messages run `tools/make-log-words.py`: problem reports keep only words of OctoMX's
own messages in log lines.

## Package contents

**Windows** (`OctoMX-<d>-win64/`): `octomx.exe`, `qt.conf`, the DLLs found by walking PE imports
from the exe and the plugins (Qt6Core, Qt6Gui, Qt6Widgets, Qt6Network, Qt6Sql, libc++,
libunwind), plugins `platforms/qwindows.dll`, `tls/qschannelbackend.dll`,
`sqldrivers/qsqlite.dll`, `imageformats/qico.dll`, `fonts/` (the LGPL UI font as separate
files), the notices. Deliberately not shipped (the dev `tools/package-win.sh` ships them):
`styles/` (the app's ClassicStyle sits on Qt's built-in "Windows" style), `iconengines/`,
other image formats, `networkinformation/`, `multimedia/`, `opengl32sw.dll`, translations,
`Qt6Test.dll`.

**Languages** [lang-1, pkg-1c]: nothing beside the program. Every `translations/octomx_<lang>.ts` is compiled
by lrelease and embedded in the program, and so is Qt's own `qtbase_<lang>.qm` for each of them (the standard
buttons and dialogs; the program uses only qtbase modules: Core, Gui, Widgets, Network, Sql, DBus, Concurrent),
copied from the Qt installation's `translations/` at configure time (src/ui/CMakeLists.txt). So the Windows zip,
the Linux archive, the `.deb` and the Mac bundle ship no translation files, and Qt's `translations/` folder is
not shipped (above). When the Qt installation lacks `qtbase_<lang>.qm` for a language, the configure only
warns; `tools/release.sh` then fails the build step. The Mac bundle lists the shipped languages in
`CFBundleLocalizations` of its Info.plist (src/app/CMakeLists.txt), the key Qt's own `qt_add_translations`
writes into a bundle; `tools/mac/verify.sh` checks it against `translations/`.

**Linux** (`OctoMX-<d>-linux-x86_64/`): launcher `octomx`, `bin/octomx` (+ `bin/qt.conf`:
`Prefix=..`, `Libraries=lib`, `Plugins=plugins`), `lib/` with every library `ldd` resolves inside
the Qt tree (Qt6 Core/Gui/Widgets/Network/Sql/DBus/XcbQpa, ICU 73) plus the X11 helper
libraries the xcb plugin needs and that desktops without Qt often lack (libxcb-cursor,
-icccm, -image, -keysyms, -render-util, -util, libxkbcommon-x11), `plugins/` (platforms xcb +
offscreen, compose input context, tls openssl + certonly, sqlite, ico), `share/applications/
octomx.desktop` + `share/icons/hicolor/{48x48,256x256}/apps/octomx.png`,
`install-desktop-entry.sh`, `fonts/`, the notices. The launcher only forces `QT_QPA_PLATFORM=xcb`
when the environment asks for a platform the bundle does not have (e.g. wayland); `bin/octomx`
runs directly too, which is what the app's own OS integration (link handlers, autostart) uses.
The desktop file id is `octomx.desktop` (a legacy entry of a copy installed before 5.0 is moved by
the program and by `install-desktop-entry.sh` when it points into the same folder), the same id the app writes when it registers itself as
link handler, so there is only one menu entry.

## What the verification proves

Both scripts unpack the **archive** (not the dist folder) into a fresh work dir and fail on any
problem.

`verify-linux.sh`:
1. every `NEEDED` entry of every ELF file is bundled or on a base-system allow list; `env -i ldd`
   shows nothing "not found"; no Qt / ICU / xcb-util library resolves outside the bundle; reports
   the glibc / GLIBCXX floor and the full list of system libraries used;
2. `bin/octomx` is stripped, has RUNPATH `$ORIGIN/../lib` and does not contain the corrupting hook;
3. `env -i HOME=<scratch> PATH=/usr/bin:/bin QT_QPA_PLATFORM=offscreen octomx --demo --screenshot`;
4. the real core under `env -i` with a throwaway `--profile` (own ports 47101-47107, UPnP/NAT-PMP
   off, incoming dir in the profile): runs a UI script (wait 45 s, screenshot, search "big buck
   bunny", `expect-rows searchResults 1`, screenshot); checks the log for networks coming online,
   web index sites answering over HTTPS (Qt TLS through the system libssl.so.3), the SQLite
   database; samples `/proc/<pid>/maps` to show that every Qt library and plugin was mapped from
   the bundle.

`verify-win.sh`:
1. `llvm-objdump -p` / `llvm-readobj`: GUI subsystem, VERSIONINFO + icon, no `.debug_*` sections,
   no test files; every import of every shipped PE file is shipped or a Windows system DLL, and
   every shipped DLL is imported by something (minimal);
2. no corrupting hook in `octomx.exe`;
3. wine under `env -i` (PATH=/usr/bin:/bin, no WINEPATH, the Windows-side PATH is printed and
   checked), started from an empty directory: `--demo --screenshot` on a private Xvnc;
4. the real core the same way (ports 47201-47207) with the same UI script (60 s + 25 s);
   `WINEDEBUG=+loaddll` lists every native module loaded, all must come from the package
   folder, and qwindows, qschannelbackend and qsqlite must be among them; the log must show
   networks online, HTTPS web search hits (schannel) and the SQLite database.

Screenshots of both runs are left in `build/release/verify-*/` (`demo.png`, `real-online.png`,
`real-search.png`); look at them.

## Signing and the self-update [upd-1]

The program installs newer releases itself (Settings ▸ Miscellaneous ▸ System Integration ▸ Updates; default "Install new versions automatically"). It trusts a release only through the
signature of its `SHA256SUMS`:

* **The key.** An Ed25519 key made with OpenSSL (`openssl genpkey -algorithm ED25519`), private half
  at `keys/release_ed25519.pem` in the checkout (directory mode 700, file mode 600). `keys/` and
  `*.pem` are in `.gitignore`, and `tools/make-source-tree.sh` refuses to copy `keys/`, any `.pem`
  and any file holding a private key, so it is never published. The public half is a table in
  `src/api/update_keys.cpp` (id `6b4bb49f391b4521` = first 16 hex digits of the SHA-256 of the raw
  public key). **Keep a copy of the private key offline (an encrypted USB stick and a printed
  copy of `openssl pkey -in keys/release_ed25519.pem -outform DER | base64`); whoever has it can
  publish updates that every installed OctoMX accepts.**
* **Signing.** `tools/release.sh` calls `tools/release/sign.sh dist/SHA256SUMS` after the checksums:
  `openssl pkeyutl -sign -rawin` over the exact bytes of `SHA256SUMS`, checked with
  `openssl pkeyutl -verify` before it is written, and refused when the key's public half is not in
  `update_keys.cpp`. `MX_RELEASE_KEY=<file>` uses another key file. Without a key the release is
  built anyway and the summary says in capitals that it is UNSIGNED: such a release is never
  installed automatically (users get the download page), so do not publish one by accident.
* **Upload** all assets, and nothing else that starts with `OctoMX-`: `OctoMX-<v>-win64.zip`,
  `OctoMX-<v>-linux-x86_64.tar.xz`, `OctoMX-<v>-macos-universal.zip`, `octomx_<v>_amd64.deb`,
  `SHA256SUMS`, `SHA256SUMS.sig` (exactly the files of `SHA256SUMS`, which `check-assets.py` checked:
  a second `OctoMX-...-win64.zip` on the release, even an old one, could be the one a 5.x takes). A
  release without `SHA256SUMS.sig` is only offered as a download page. The `.deb` is one more line
  of `SHA256SUMS`: the updaters of 5.2 to 5.15 read that file line by line into a table and only
  look up the name of their own archive, so they ignore it (`tests/update_e2e/e2e.sh` proves it with
  the `.deb` in B's release).
* **Verification.** `verify-linux.sh` / `verify-win.sh` run the packaged program's own verifier
  (`octomx --verify-update <dist dir>`, `octomx --verify-manifest <package dir>`; under wine with
  `--verify-report <file>`), so the shipped code itself checks the signature, every archive hash and
  every file of the manifest, and they check that the binary has no test key hook.
* **Test key hook.** Tests trust a throwaway key through `mx::upd::addTestTrustedKey()`, which only
  exists when the build has `MX_TEST_HOOKS=ON` (CMake defines `MX_UPDATE_TEST_HOOKS` for it).
  `tools/release.sh` always configures `MX_TEST_HOOKS=OFF`, fails if the cache says otherwise, and
  the verify scripts fail when the binary contains the hook's log text.
* **Rotation.** Make a new key, add its public half as a second line in `update_keys.cpp`, publish
  one release signed with the OLD key (it then carries both), and sign later releases with the new
  key; drop the old line in a later release.
* **Lost or leaked key.** Versions that only know the lost key cannot verify anything newer. Publish
  a release by hand that carries a new public key (and, if the old key leaked, without the old
  one), signed with the new key; installed versions then show the download page for it ("signed
  with a key this version does not know"), users install it once by hand, and from then on updates
  are automatic again. Say so in the release notes.

What a client does with a release: `src/api/mx/update_install.h`, `src/api/mx/update_download.h`,
`src/ui/update_ui.h` (download into `<profile>/updates/`, unpack into `<program dir>/.new-<v>/`,
check the tree against its `MANIFEST.txt`, swap with a journal, old files in
`<program dir>/.old-<v>/` until the next start).

Test releases: `tools/release.sh --out build/<dir> --version 5.2.0` builds everything under
`build/<dir>` (build trees, logs, `dist/`) with another version number (CMake
`-DCMAKE_PROJECT_OctoMX_INCLUDE=tools/release/version-override.cmake -DMX_VERSION_OVERRIDE=5.2.0`),
without touching `dist/` or the version line. The update end-to-end test uses this
(`tests/update_e2e/e2e.sh`).

Without the release key [ren-1]: `tools/release.sh --test-hooks --out build/e2eA` and
`tools/release.sh --test-hooks --version 5.2.0 --out build/e2eB` build packages WITH the test hooks
(never signed, never verified, never to be published), and
`tests/update_e2e/e2e.sh --a build/e2eA/dist --b build/e2eB/dist ... --throwaway-key` signs a copy
of B's `SHA256SUMS` with a throwaway Ed25519 key made in its work folder and passes the public key
to A in `MX_UPDATE_TEST_PUBKEY`, which only builds with test hooks read.

The real-core run of the verification has no update check (`updates/mode` off) and
`MX_OVERLAY_DISCOVERY=0`: a release run contacts neither GitHub nor the live OctoMX network.

## The Debian package and the APT repository [pkg-1]

`tools/release.sh` makes `dist/octomx_<v>_amd64.deb` right after the Linux archive, with
`tools/release/pack-deb.sh dist/OctoMX-<d>-linux-x86_64 dist`: the bundle as it is (checked against
its `MANIFEST.txt`, so the binaries are the archive's byte for byte) in `/opt/octomx`, the marker
`/opt/octomx/system-package.txt` (the updater then only tells about new versions: "Check for
Updates" and the automatic check say that the package manager installs them, nothing is downloaded,
the self-updater settings are disabled with that reason), `/usr/bin/octomx`, the menu entry with the
three link and file types, [ver-1] the theme file type `application/x-octomx-theme`
(`/usr/share/mime/packages/octomx-theme.xml`) with its hidden entry `octomx-theme.desktop` (the
program then writes no copy of either for the user, `OsIntegration::registerThemeFiles()`), the icons, AppStream metainfo, `copyright` and `changelog.gz`, [pkg-2] the lintian overrides with their reasons, and the
repository: `/etc/apt/sources.list.d/octomx.sources` (with the repository key in `Signed-By`) and
`/etc/apt/preferences.d/octomx.pref` (the repository may give the `octomx` package only), both
conffiles. Depends comes from the ELF files: every `NEEDED` library not in the bundle, mapped to its
package by `tools/release/files/deb/depends.txt`, `libc6 (>=` the highest `GLIBC_` version`)`,
`libstdc++6 (>=` the GCC of the highest `GLIBCXX_`/`CXXABI_` version`)`. No maintainer scripts: the
menu, icon and MIME caches are refreshed by the triggers of desktop-file-utils, hicolor-icon-theme and
shared-mime-info. The package is reproducible: every time stamp is the commit time
(`SOURCE_DATE_EPOCH`), owners root, fixed modes and order. `tools/release/check-deb-depends.py`
checks the Depends against the package indexes of the distributions (below).

### The repository key (once)

The repository is signed with its own OpenPGP key, never the release key. Ed25519 with an expiry is
what apt accepts on Ubuntu 24.04 to 26.04 and Debian 13 (apt 3 refuses RSA under 2048 bits, DSA and
SHA-1 signatures; Ed25519 with SHA-512 is fine for gpgv and sqv). On an offline computer, in an empty
GnuPG folder kept with the release key:

```bash
export GNUPGHOME=/path/to/octomx-apt-gnupg; mkdir -m 700 -p "$GNUPGHOME"
gpg --batch --passphrase '' --quick-gen-key "OctoMX APT repository <https://octomx.com/apt>" ed25519 sign 5y
FPR=$(gpg --with-colons --list-secret-keys | awk -F: '$1=="fpr"{print $10; exit}')
gpg --armor --export-options export-minimal --export "$FPR" > tools/release/files/deb/octomx-archive-keyring.asc
gpg --armor --export-secret-keys "$FPR" > octomx-apt-secret.asc          # backup, offline
cp "$GNUPGHOME/openpgp-revocs.d/$FPR.rev" octomx-apt-revocation.rev       # backup, offline
```

(Without `--passphrase ''` gpg asks for one: better, if the signing computer can ask.) Commit the
`.asc` (the public key only; `pack-deb.sh` refuses a secret key). Back up the secret key, the
revocation certificate and the passphrase like the release key. Five years: a month before the
expiry, `gpg --quick-set-expire "$FPR" 5y`, export the `.asc` again and publish a release with it
(the package's `octomx.sources` carries the new expiry to every user with the next upgrade; a user
who never upgrades meanwhile gets "EXPKEYSIG" from apt update and installs the next `.deb` by hand).
A new key: ship it in one release's `octomx.sources` while the old one still signs (`Signed-By` may
hold both keys, one block after the other), then sign with the new one.

### Steps of a release, in order

Before the first step, while the source can still change [ed3k-12]: the ed3k node list built into the
program (ed3k bootstrap.md 1 source 5). Take the newest `data/config/nodes.ed3knod` eMuleQt published
(their node list: NOTICE says where it comes from) and run
`tools/release/refresh-ed3k-nodes.sh <that file>` (the script reads only that file and fetches nothing;
it builds `ed3k_nodelist_check` in `build/linux`, or `--build <dir>`): it checks the list with the program's
own reader (signature by the key in the file, the public network, made at most 1 hour in the future, at
least one node the program would dial), prints for the old and the new list its size, the date it was
made, its age in days and its number of entries, and replaces `src/net/ed3k/res/nodes.ed3knod` only when
the new one passes; a list that does not pass leaves the built-in one as it is and the script ends with 1.
Commit the file when it changed; the release builds compile it in.
A list is never refused for its age, so an old one still works, but a fresh one finds more nodes.

1. `tools/release.sh` (with `tools/release/files/deb/octomx-archive-keyring.asc` in the checkout,
   or `MX_APT_KEYRING=<file>`): `dist/` has the `.deb`, `SHA256SUMS` lists it, `SHA256SUMS.sig` signs it.
2. Check the dependencies against the distributions, from their own servers, each in its own new folder:
   ```bash
   I=build/indexes-$(date +%Y%m%d); mkdir -p $I
   for r in noble noble-updates questing questing-updates resolute resolute-updates jammy jammy-updates; do
     mkdir -p $I/$r && curl -sSfo $I/$r/Packages.xz http://archive.ubuntu.com/ubuntu/dists/$r/main/binary-amd64/Packages.xz; done
   for r in trixie trixie-updates bookworm bookworm-updates; do
     mkdir -p $I/$r && curl -sSfo $I/$r/Packages.xz http://deb.debian.org/debian/dists/$r/main/binary-amd64/Packages.xz; done
   python3 -I tools/release/check-deb-depends.py dist/octomx_<v>_amd64.deb \
     "Ubuntu 24.04=$I/noble/Packages.xz,$I/noble-updates/Packages.xz" \
     "Ubuntu 25.10=$I/questing/Packages.xz,$I/questing-updates/Packages.xz" \
     "Ubuntu 26.04=$I/resolute/Packages.xz,$I/resolute-updates/Packages.xz" \
     "Debian 13=$I/trixie/Packages.xz,$I/trixie-updates/Packages.xz" \
     "Ubuntu 22.04!=$I/jammy/Packages.xz,$I/jammy-updates/Packages.xz" \
     "Debian 12!=$I/bookworm/Packages.xz,$I/bookworm-updates/Packages.xz"
   ```
   (the releases with `!=` must refuse the package). Exit 0, or fix `depends.txt`.

   [pkg-2] And Debian's lintian, run in a Debian 13 base system (no root; `tests/deb/debian-base.sh`
   makes it from Debian's official cloud image and checks its SHA512SUMS, lintian.sh installs lintian
   in it with apt the first time):
   ```bash
   tests/deb/debian-base.sh 13 build/debian13      # once
   tests/deb/lintian.sh build/debian13 dist/octomx_<v>_amd64.deb
   ```
   It fails on an error or warning that is not in `tools/release/files/deb/lintian-overrides` (the
   package ships that file as `/usr/share/lintian/overrides/octomx`, each override with its reason)
   and on an override that no longer matches anything. Exit 0, or fix the package or (only for a tag
   that does not apply to a package outside the distributions) add an override with its reason.
3. Optionally the whole user path in a base system: `tests/deb/apt-proof.sh` (see there), on Ubuntu
   and on Debian 13 (`tests/deb/debian-base.sh 13`); with `APT_PROOF_REFUSE=1` on Debian 12
   (`tests/deb/debian-base.sh 12`) it checks that apt refuses the package there and changes nothing.
4. Publish the GitHub release with all assets (above), the `.deb` included. The repository's pool
   points there, so the release must exist before the next step.
5. The repository, signed with the repository key:
   ```bash
   python3 -I tools/release/apt-repo.py --deb dist/octomx_<v>_amd64.deb --out build/apt \
     --gnupghome /path/to/octomx-apt-gnupg --keyring tools/release/files/deb/octomx-archive-keyring.asc
   ```
   It lists the given `.deb` only, takes `octomx.sources` and the key from it, signs `InRelease` and
   `Release.gpg`, checks both with that key, and writes the redirect of the pool path to the GitHub
   release file into `build/apt/.htaccess`.
6. The site with the repository: `tools/site/build.sh dist --out build/site --apt build/apt`, then
   `tools/site/check.sh build/site --release dist` (it checks the indexes against the files, the
   package against `SHA256SUMS`, the redirect, and both signatures with gpgv) and
   `tools/site/deploy.sh` (it uploads `InRelease`, `Release` and `Release.gpg` last and keeps the
   by-hash files of earlier indexes).
7. Check from outside: `curl -sI https://octomx.com/apt/pool/main/o/octomx/octomx_<v>_amd64.deb`
   answers 302 with the GitHub address, `curl -s https://octomx.com/apt/dists/stable/InRelease |
   gpgv --keyring <(gpg --dearmor < tools/release/files/deb/octomx-archive-keyring.asc) -` is a good
   signature.

Decisions:

* **The .deb redirects to GitHub** (`Redirect 302` in `apt/.htaccess`): apt follows https redirects
  (not https to http) and still checks the size and SHA-256 of the file against the signed
  `Packages`, so the redirect gives nothing to trust. Fallback: `apt-repo.py --pool copy` puts the
  newest `.deb` (about 30 MB) on the hosting instead; `check.py` allows exactly that file.
* **Old versions:** the repository lists the newest version only; every older `.deb` stays on its
  GitHub release (`apt install ./octomx_<old>_amd64.deb` to go back). apt never downgrades by itself.
* **No Valid-Until:** the site is updated by hand at a release; a Valid-Until would break `apt update`
  for every user whenever a re-signing is late. A replayed old index is still noticed: the program's
  own check asks GitHub and tells about the newer version.
* **Acquire-By-Hash:** an apt that read the previous `InRelease` while a deploy runs still gets the
  `Packages` it names.
* **The repository key in `octomx.sources`** (`Signed-By` with the key block): with a separate key
  file in `/usr/share/keyrings`, `apt remove octomx` (without purge) would remove the key and keep
  the conffile, and every `apt update` would end with "E: The repository ... is not signed" (measured
  on Ubuntu 24.04). One file keeps both until purge.

## The macOS package [mac-1]

This Linux machine cannot build Mac programs, so the Mac package comes from GitHub Actions
(`.github/workflows/macos.yml`, workflow "macOS"): one universal app (arm64 + x86_64), built and
tested on an Intel runner (`macos-15-intel`) and on an Apple Silicon runner (`macos-26`; `macos-15` arm64 jobs were not picked up for lack of capacity). Every
step is a script in `tools/mac/` that also runs by hand on a Mac:

| step | script | what |
|---|---|---|
| Qt + static libraries | `tools/mac/deps.sh` | Qt 6.12.1 (the version of the other platforms) for macOS with aqtinstall (the pinned commit of `install-toolchain.sh`), zlib / OpenSSL / Boost headers / libtorrent with the versions and SHA-256 pins of `tools/build-third-party.sh`, universal; cached by the workflow; the I2P router with `tools/build-i2pd.sh mac` |
| test build | `tools/mac/build.sh build/mac` | RelWithDebInfo with tests, universal, ccache |
| release build | `tools/mac/build.sh build/mac-release --release` | Release `-O2 -g`, `MX_BUILD_TESTS=OFF`, `MX_TEST_HOOKS=OFF` |
| package | `tools/mac/package.sh build/mac-release out/package` | `OctoMX.app` (macdeployqt, only the plugins we use, fonts and notices in `Contents/Resources`, `notices.sh mac`), ad-hoc signature, `MANIFEST.txt` beside the app (`tools/mac/manifest.sh`), `OctoMX-<v>-macos-universal.zip` (ditto), `octomx.dSYM.zip` (keep it, not shipped) |
| verification | `tools/mac/verify.sh <zip> out/verify` | unpacks the zip, Info.plist, architectures and links of every Mach-O file, codesign / spctl, no test hooks, `octomx --verify-manifest`, a demo start with the real Cocoa platform |
| tests | `tools/mac/test.sh`, `tools/mac/test-cocoa.sh` | the whole ctest suite (offscreen), the UI tests again with Cocoa; skips with reasons in `tools/mac/test-skips.txt`; `MX_TEST_PART=<part>` runs one part of `tools/mac/test-parts.txt` |
| test programs for the test jobs | `tools/mac/test-tree.sh pack build/mac <dir> <arch>` / `unpack <dir> build/mac` | the test build tree without object files, static libraries and CMake's work folders, each program thinned to the runner's architecture, `tar` + `zstd --long` |
| screenshots | `tools/mac/shots.sh` | the real app (Cocoa), 1x and `QT_SCALE_FACTOR=2` |
| live smoke test | `tools/mac/smoke.sh` | the packaged app with the real core and networks, a Big Buck Bunny download from a merged row (mxcli), the Internet Archive file through the HTTP network with its SHA-1 checked |

**How a run is laid out [macci-1].** `macos.yml` calls `macos-arch.yml` once per kind of Mac
(arm64 on `macos-26`, x86_64 on `macos-15-intel`). Each has one build job ("Build, package": the
build with the tests, the release build, the package, its verification, the screenshots; it uploads
`octomx-macos-package-built-on-<arch>` and the test programs `octomx-macos-tests-<arch>`) and then
one test job per part of `tools/mac/test-parts.txt` ("Test part 1" to "Test part 4"), all at the same
time, each on its own runner: it restores Qt from the cache, downloads and unpacks the test programs
and runs its part without compiling (the test programs are about 0.3 GB, downloaded and unpacked in
under a minute). Parts 1 to 3 run the offscreen ctest suite, about 18 minutes each; part 1 alone gets
the 1,167 extra loopback addresses of the Soulseek tests; part 4 runs the UI tests with Cocoa and the
live smoke test with the package of its build job. Each job writes a summary (tests run, failed,
retried, the slowest ten, the duration) and uploads its logs as
`octomx-macos-logs-<arch>-part-<part>-attempt<n>` (the build job: `-build-attempt<n>`). GitHub runs at
most 5 macOS jobs of the account at once (free plan), so the 10 jobs of a run queue. A green run took
51 minutes with a warm compiler cache (run 48810514660; builds of 9 and 16 minutes) and takes about 70
when the cache is only partly warm (builds of 30 and 42 minutes); the single job per Mac took about
110. A longer build adds its minutes to the run one for one: the tests wait for it.

* **A failed part** (a lost runner, a failed test, or "The job was not acquired by Runner of type
  hosted": GitHub had no Mac of that kind free and cancelled the job): when the run has ended,
  `gh run rerun <run id> --failed` repeats only the failed and cancelled parts (23 minutes in run
  48810514660, 5 of them waiting for a runner); the build job is not run again, and the parts take the
  test programs the build job uploaded in the first attempt (kept 7 days; after that rerun the whole
  run). `fetch-mac.sh` refuses the run until every job is green and says so.
* **Which test runs where** is only in `tools/mac/test-parts.txt`. Every test of the build is in
  exactly one part: a test listed twice fails the run; a test that is not listed runs in the part
  marked `new` and the run shows a warning to add it. After a run, share the tests out again from
  its durations: `python3 tools/mac/test-parts.py plan <the ctest-part-*.xml of both kinds of Mac> --write`.
* **A second try** of a failed test (`ctest --repeat until-pass:2`) is on: the run stays green only
  if the second try passes, and the test is named "passed on the second try" in the job summary, as
  a warning of the run and by `fetch-mac.sh`. The switch is `MX_TEST_RETRY` in `macos-arch.yml`.
* The `ref` input must name a commit that has `tools/mac/test-parts.txt` and `tools/mac/test-tree.sh`
  (commits after 5.15): the workflow runs the scripts of the commit it builds.

**For a release commit:**

1. Start the workflow for the commit (or tag) that is being released:
   `gh workflow run macOS --ref main -f ref=<commit sha>` (any branch that has the
   workflow file works as `--ref`; the `ref` input is what gets built). `gh run watch <run id>`.
2. When the run is green: `tools/release/fetch-mac.sh <run id>` checks that every job of the run
   is green (for both kinds of Mac the build job and every part of `tools/mac/test-parts.txt`),
   downloads the package artifact (`octomx-macos-package-built-on-arm64`, else `-x86_64`; the arm64
   one is published: built with the newer Xcode, and its live test ran on Apple Silicon), checks
   that it was built from HEAD (`commit:` in `package-info.txt`; `--any-commit` makes that a
   warning), that it is the archive the build recorded and the one the live test part ran (its
   SHA-256), lists the tests that passed only on the second try, checks the version, unpacks it here
   with its symbolic links, checks every file against `MANIFEST.txt` (`tools/mac/check-manifest.py`),
   reads `Info.plist` back and prints the signature lines of the run, then copies
   `OctoMX-<v>-macos-universal.zip` into `dist/`.
3. `tools/release.sh` as usual: `SHA256SUMS` lists the macOS zip next to the Windows and Linux
   archives (same version), and `sign.sh` signs it with the others.
4. Upload the zip with the other assets.

**Minimum macOS: 14.4**, the version the Qt 6.12.1 frameworks are built for (their LC_BUILD_VERSION);
`tools/mac/build.sh` reads it and puts it in `LSMinimumSystemVersion`.

**Signing.** The app has an ad-hoc signature (`codesign -s -`): no Apple Developer account. Users
open it the first time with right-click > Open (README-mac.txt says so). The hook for a Developer
ID is in `package.sh` and off: `MX_MAC_SIGN_IDENTITY` (a certificate in the keychain: hardened
runtime + timestamp) and `MX_MAC_NOTARY_PROFILE` (notarytool + stapler). To switch it on later,
import the certificate into a temporary keychain in the workflow from the repository settings; nothing
else changes.

**Updates on macOS.** The update check and the box work as on the other platforms; the asset
name is `OctoMX-<v>-macos-universal.zip` (`mx::upd::archiveName`). The Mac version does not
replace its own bundle (not proven on a real Mac: the swap of a signed bundle, the quarantine flag),
so it offers the download page and says why; Settings shows only "Only tell me" and "Do not check".

## Folders with legacy starter files [upd-2]

Copies installed before 5.0 could update themselves to 5.0 only through packages under the old
package names (`WinMX-<v>-<platform>`), which held small starter files under the old program file
names (`winmx.exe`, resp. `winmx` + `bin/winmx`) next to the real program. Releases no longer have
such packages, but folders updated that way exist, and the updater keeps them working:

* Such a folder is a published package like any other (its manifest lists `octomx.exe` /
  `bin/octomx`; `Layout::bridged` says that it also lists starter files) and takes the normal
  `OctoMX-<v>-<platform>` asset; a 5.x never takes an asset under the old package name
  (`isPackageArchiveName()` only matches `OctoMX-`).
* The swap **keeps the starter files in place** (`legacyStarterFiles()` in `update_install.cpp`):
  they are left out of the journal's file lists, so the swap, the roll-back and the recovery never
  move them (the journal names them on `k <path>` lines), and those still exactly as installed are
  appended to the new `MANIFEST.txt` after a line
  `# kept in place from <v> (starter files under the legacy program names, not part of this package):`,
  so the installed manifest keeps listing them and the next update keeps them again. A starter file
  the user changed stays too but is no longer listed. `tests/ui/tst_update_bridge.cpp` covers this.
* The update journal and the signature file keep their format identifiers (`kJournalHeader`,
  `kSignatureHeader` in `update_install.cpp`), so a journal left by an earlier version is finished,
  and every installed copy reads the signature.
* This code must stay as long as such folders may exist.

## Re-running after code changes

Just run `tools/release.sh` again: it wipes and reconfigures `build/release-{linux,win}`, rebuilds,
replaces `dist/OctoMX-<v>-*` and the archives, and re-verifies. Real-network checks depend on the
internet (a web index site or an eD2k server may be down): the network lines are WARN, the
summary requires at least two internet networks online and at least one HTTPS index answering.

## Changing what is shipped

* A new Qt plugin family: add it to `PLUGINS` in `pack-win.sh` / `pack-linux.sh`. The import walk
  adds its DLLs; `verify-win.sh` fails if a shipped DLL becomes unused.
* A new third-party library: add its licence text and a section to `notices.sh`.
* The Qt third-party list is generated from Qt's SBOM (`toolchain/qt/<ver>/<arch>/sbom/`); the
  licence texts come from Qt's `LICENSES/` (`tools/release/files/licenses/qt/`, fetched from
  github.com/qt/qtbase at tag 6.12.1). After a Qt upgrade, refresh that folder.

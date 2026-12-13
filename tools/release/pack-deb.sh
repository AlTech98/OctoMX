#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/release/pack-deb.sh <bundle dir> <out dir> [--keyring <public key .asc>] [--no-repo]
# [pkg-1] Makes <out dir>/octomx_<version>_amd64.deb for Debian and Ubuntu from the Linux bundle
# (dist/OctoMX-6.0-linux-x86_64/, the folder the tar.xz is made of; called by tools/release.sh).
#
#   /opt/octomx/                         the bundle, every file byte for byte as in the tar.xz (checked
#                                        against its MANIFEST.txt before and after), plus
#   /opt/octomx/system-package.txt       the marker: the program never updates itself, it says that the
#                                        package manager installs new versions (src/api/mx/update_install.h)
#   /usr/bin/octomx                      -> /opt/octomx/octomx (the start script)
#   /usr/share/applications/octomx.desktop   the bundle's menu entry, Exec=/opt/octomx/octomx %U, with
#                                        the MIME types (magnet:, ed2k:// links, .torrent files)
#   /usr/share/applications/octomx-theme.desktop  [ver-1] the hidden entry that opens .octotheme files
#   /usr/share/mime/packages/octomx-theme.xml      and their type application/x-octomx-theme, for all users
#                                        (tools/release/files/deb/; the same as the program writes for
#                                        one user, which it then leaves out: OsIntegration::registerThemeFiles)
#   /usr/share/icons/hicolor/{48x48,256x256}/apps/octomx.png
#   /usr/share/metainfo/io.github.robtacconelli.octomx.metainfo.xml   AppStream (software centres)
#   /usr/share/doc/octomx/copyright, changelog.gz
#   /usr/share/lintian/overrides/octomx  [pkg-2] the lintian tags that do not apply to a package outside
#                                        the distributions, each with its reason (tools/release/files/deb/
#                                        lintian-overrides; tests/deb/lintian.sh checks the package)
#   and, when the repository key is there (tools/release/files/deb/octomx-archive-keyring.asc, or
#   --keyring; --no-repo leaves them out), the OctoMX APT repository:
#   /etc/apt/sources.list.d/octomx.sources   conffile, "Enabled: no" turns it off; the public key is
#                                            in it (Signed-By with the key block, apt 2.3.10 and newer),
#                                            so the repository entry and its key are one file: "apt
#                                            remove" keeps both and "apt update" keeps working, "apt
#                                            purge" removes both (a key file outside /etc would go at
#                                            remove and leave an entry that apt refuses: "is not signed")
#   /etc/apt/preferences.d/octomx.pref       conffile, the repository only ever gives the octomx package
#
# No maintainer scripts: the menu entry, the icons and the MIME types are picked up by the dpkg
# triggers of desktop-file-utils (/usr/share/applications), gtk-update-icon-cache (hicolor) and
# shared-mime-info on every release this package is for; purge removes the conffiles and nothing
# else, nothing in any home folder.
#
# Version: [ver-1] the shown version as the other package names (tools/release/mxversion.py deb: 6.0.0 ->
# 6.00, 6.0.1 -> 6.00.1), no Debian revision: dpkg compares the digits as numbers, 5.9 < 5.10 < 5.15 <
# 6.00 < 6.00.1 < 6.01 < 6.10, and 6.00 is the same version as 6.0 (tests/deb/apt-proof.sh checks it).
# A rebuild of the same release would be the next version.
# Depends: from the NEEDED entries of every ELF file that the bundle does not ship (and the libraries
# Qt opens at run time), mapped to package names by tools/release/files/deb/depends.txt; a soname
# missing there stops the build. libc6 (>= highest GLIBC_ version of the binaries), libstdc++6 by
# the table below (GLIBCXX / CXXABI versions -> the GCC release that brought them).
# Reproducible: the same bundle and SOURCE_DATE_EPOCH give the same bytes (mtimes set to it, owner
# root, sorted, xz single-threaded). Without SOURCE_DATE_EPOCH the time of MANIFEST.txt is used.
# Environment: MX_DEB_MAINTAINER (the Maintainer field).
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
[ $# -ge 2 ] || { sed -n 3,9p "$0" >&2; exit 2; }
BUNDLE=$(realpath "$1"); OUTDIR=$(realpath -m "$2"); shift 2
F=$ROOT/tools/release/files/deb
KEYRING=$F/octomx-archive-keyring.asc
REPO=1
while [ $# -gt 0 ]; do
  case "$1" in
    --keyring) KEYRING=$(realpath "$2"); shift ;;
    --no-repo) REPO=0 ;;
    *) echo "pack-deb: unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
MAINT=${MX_DEB_MAINTAINER:-OctoMX project <https://github.com/robtacconelli/OctoMX/issues>}
die() { echo "pack-deb: $*" >&2; exit 1; }
[ -f "$BUNDLE/MANIFEST.txt" ] || die "no MANIFEST.txt in $BUNDLE"
FULL=$(sed -n 's/^version \([0-9.]*\)$/\1/p' "$BUNDLE/MANIFEST.txt")
PLAT=$(sed -n 's/^platform \(.*\)$/\1/p' "$BUNDLE/MANIFEST.txt")
[[ "$FULL" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "MANIFEST.txt has no version x.y.z"
[ "$PLAT" = linux-x86_64 ] || die "not a linux-x86_64 bundle ($PLAT)"
DEBV=$(python3 -I "$ROOT/tools/release/mxversion.py" deb "$FULL")   # [ver-1] 6.0.0 -> 6.00, 6.0.1 -> 6.00.1
DEB=octomx_${DEBV}_amd64.deb
SDE=${SOURCE_DATE_EPOCH:-$(stat -c %Y "$BUNDLE/MANIFEST.txt")}
export SOURCE_DATE_EPOCH=$SDE
export LC_ALL=C TZ=UTC
umask 022

# ---- the bundle is what its manifest says (the same check the self-update makes)
check_tree() { # <dir>: every file of MANIFEST.txt with its SHA-256, and nothing else but the marker
  local d=$1 bad
  bad=$(cd "$d" && awk '/^[0-9a-f]{64} [0-9]+ /{print $1"  "$3}' MANIFEST.txt | sha256sum -c --quiet 2>&1 | head -n3) || true
  [ -z "$bad" ] || die "$d differs from its MANIFEST.txt: $bad"
  local listed found
  listed=$(awk '/^[0-9a-f]{64} [0-9]+ /{print $3}' "$d/MANIFEST.txt" | sort)
  found=$(cd "$d" && find . -type f ! -path ./MANIFEST.txt ! -path ./system-package.txt -printf '%P\n' | sort)
  [ "$listed" = "$found" ] || die "$d has files that MANIFEST.txt does not list (or the other way round)"
}
check_tree "$BUNDLE"

WORK=$(mktemp -d "${TMPDIR:-/tmp}/pack-deb.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
S=$WORK/root
mkdir -p "$S/opt" "$S/DEBIAN"
cp -a "$BUNDLE" "$S/opt/octomx"

# ---- the marker (format: src/api/mx/update_install.h, systemPackageOf())
cat > "$S/opt/octomx/system-package.txt" <<'EOF'
# OctoMX was installed by a system package (octomx for Debian and Ubuntu). The package manager
# installs new versions: OctoMX tells you about them and never replaces its own files.
manager apt
package octomx
EOF
# the "upgrade" line (the command the program shows) only when the package adds the repository below;
# without it a newer version is a new .deb from the download page, which the program's box opens

mkdir -p "$S/usr/bin" "$S/usr/share/applications" "$S/usr/share/metainfo" "$S/usr/share/doc/octomx"
ln -s /opt/octomx/octomx "$S/usr/bin/octomx"
# the bundle's menu entry with the folder filled in (comments of the template dropped)
{ echo "# OctoMX menu entry and link handler for all users (package octomx). Whether OctoMX opens"
  echo "# magnet: and ed2k:// links and .torrent files is each user's choice (Settings > Miscellaneous)."
  grep -v '^#' "$BUNDLE/share/applications/octomx.desktop" | sed 's|@PREFIX@|/opt/octomx|g'; } \
  > "$S/usr/share/applications/octomx.desktop"
grep -q '^Exec=/opt/octomx/octomx %U$' "$S/usr/share/applications/octomx.desktop" || die "unexpected Exec line in the menu entry"
grep -q '^MimeType=x-scheme-handler/magnet;x-scheme-handler/ed2k;application/x-bittorrent;$' "$S/usr/share/applications/octomx.desktop" \
  || die "the menu entry does not list the three types"
# [ver-1] the theme file type and its hidden entry (no menu entry: NoDisplay)
mkdir -p "$S/usr/share/mime/packages"
cp "$F/octomx-theme.xml" "$S/usr/share/mime/packages/octomx-theme.xml"
cp "$F/octomx-theme.desktop" "$S/usr/share/applications/octomx-theme.desktop"
for size in 48x48 256x256; do
  mkdir -p "$S/usr/share/icons/hicolor/$size/apps"
  cp "$BUNDLE/share/icons/hicolor/$size/apps/octomx.png" "$S/usr/share/icons/hicolor/$size/apps/octomx.png"
done
DATE=$(date -u -d "@$SDE" +%Y-%m-%d)
cat > "$S/usr/share/metainfo/io.github.robtacconelli.octomx.metainfo.xml" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<component type="desktop-application">
  <id>io.github.robtacconelli.octomx</id>
  <metadata_license>CC0-1.0</metadata_license>
  <project_license>GPL-3.0-or-later</project_license>
  <developer id="io.github.robtacconelli">
    <name>OctoMX project</name>
  </developer>
  <name>OctoMX</name>
  <summary>File sharing with the classic 90s interface</summary>
  <description>
    <p>OctoMX is a file-sharing client with the gray windows, black lists and green text of the 90s
    clients, on the networks that are alive today: BitTorrent, eD2k and Kad, Gnutella, HTTP mirrors
    and its own serverless peer network for chat rooms, private messages and browsing.</p>
    <p>One search asks every network, and one download can take its blocks from several networks
    at once; every block is verified before it is kept.</p>
  </description>
  <launchable type="desktop-id">octomx.desktop</launchable>
  <url type="homepage">https://octomx.com/</url>
  <url type="bugtracker">https://github.com/robtacconelli/OctoMX/issues</url>
  <url type="vcs-browser">https://github.com/robtacconelli/OctoMX</url>
  <provides>
    <binary>octomx</binary>
    <mediatype>application/x-bittorrent</mediatype>
    <mediatype>application/x-octomx-theme</mediatype>
  </provides>
  <categories>
    <category>Network</category>
    <category>FileTransfer</category>
    <category>P2P</category>
  </categories>
  <content_rating type="oars-1.1"/>
  <releases>
    <release version="$DEBV" date="$DATE"/>
  </releases>
</component>
EOF

# ---- copyright: OctoMX's notice, the third-party notices and every licence text that is not in
# /usr/share/common-licenses (those are named), as Debian expects them in one file
{
  cat <<EOF
OctoMX $DEBV for Debian and Ubuntu (package octomx)

Source: https://github.com/robtacconelli/OctoMX (tag v$FULL)
This package installs the OctoMX release for Linux under /opt/octomx, unchanged. That folder also
holds the notices below as LICENSE.txt, NOTICE.txt, SOURCE.txt, THIRD-PARTY-NOTICES.txt and the
licence texts in licenses/ (the paths "licenses/..." below are /opt/octomx/licenses/...).

OctoMX is licensed under the GNU General Public License, version 3 or later. On Debian systems
the complete text of the GNU General Public License version 3 is in
/usr/share/common-licenses/GPL-3.

EOF
  cat "$BUNDLE/NOTICE.txt"; echo; echo
  cat "$BUNDLE/THIRD-PARTY-NOTICES.txt"; echo; echo
  echo "Licence texts"
  echo "============="
  (cd "$BUNDLE" && find licenses -type f \( -name '*.txt' -o -name '*.md' -o -name 'COPYING*' \) | sort) | while IFS= read -r l; do
    same=""
    for c in /usr/share/common-licenses/*; do
      # [pkg-2] the file itself, not a link to it (GPL -> GPL-3): the name says the version
      [ -f "$c" ] && [ ! -L "$c" ] && cmp -s "$BUNDLE/$l" "$c" && { same=$c; break; }
    done
    echo
    if [ -n "$same" ]; then
      echo "$l: the same text as $same"
    else
      echo "----- $l"; echo; cat "$BUNDLE/$l"
    fi
  done
} > "$S/usr/share/doc/octomx/copyright"
# changelog of a native package (no Debian revision): changelog.gz
{
  printf 'octomx (%s) stable; urgency=medium\n\n' "$DEBV"
  # [pkg-2] the address on a line of its own: a changelog line has at most 80 characters
  printf '  * OctoMX %s. What is new:\n    https://github.com/robtacconelli/OctoMX/releases/tag/v%s\n\n' "$DEBV" "$FULL"
  printf ' -- %s  %s\n' "$MAINT" "$(date -u -R -d "@$SDE")"
} | gzip -9n > "$S/usr/share/doc/octomx/changelog.gz"
mkdir -p "$S/usr/share/lintian/overrides"
cp "$F/lintian-overrides" "$S/usr/share/lintian/overrides/octomx"

# ---- the repository (sources, pin, keyring): only with the repository's public key
CONFFILES=()
if [ $REPO = 1 ] && [ -f "$KEYRING" ]; then
  mkdir -p "$S/etc/apt/sources.list.d" "$S/etc/apt/preferences.d"
  cp "$F/octomx.pref" "$S/etc/apt/preferences.d/octomx.pref"
  GH=$(mktemp -d "$WORK/gnupg.XXXXXX")
  SHOWN=$(gpg --homedir "$GH" --batch --with-colons --show-keys "$KEYRING" 2>/dev/null) || die "cannot read the repository key $KEYRING"
  FPR=$(awk -F: '$1=="fpr"{print $10; exit}' <<<"$SHOWN")
  [ -n "$FPR" ] || die "no OpenPGP key in $KEYRING"
  awk -F: '$1=="sec"||$1=="ssb"{exit 1}' <<<"$SHOWN" || die "$KEYRING holds more than the public part: only the public key goes into the package"
  [ "$(grep -c '^pub:' <<<"$SHOWN")" = 1 ] || die "$KEYRING must hold exactly one key"
  grep -q '^-----BEGIN PGP PUBLIC KEY BLOCK-----' "$KEYRING" || die "$KEYRING is not an ASCII-armored public key"
  # the key block as a deb822 multi-line value: each line indented by one space, an empty line as " ."
  python3 -I - "$F/octomx.sources" "$KEYRING" > "$S/etc/apt/sources.list.d/octomx.sources" <<'PY' || die "cannot write octomx.sources"
import sys
tpl = open(sys.argv[1], encoding="utf-8").read()
key = [l.rstrip() for l in open(sys.argv[2], encoding="utf-8").read().strip().splitlines()]
start = key.index("-----BEGIN PGP PUBLIC KEY BLOCK-----")
end = key.index("-----END PGP PUBLIC KEY BLOCK-----")
block = "\n".join(" " + (l if l else ".") for l in key[start:end + 1])
assert tpl.count("Signed-By: @OCTOMX_ARCHIVE_KEY@\n") == 1
sys.stdout.write(tpl.replace("Signed-By: @OCTOMX_ARCHIVE_KEY@\n", "Signed-By:\n" + block + "\n"))
PY
  CONFFILES=(/etc/apt/sources.list.d/octomx.sources /etc/apt/preferences.d/octomx.pref)
  echo "repository: octomx.sources (with the key $FPR) and octomx.pref"
  echo "upgrade sudo apt update && sudo apt upgrade" >> "$S/opt/octomx/system-package.txt"
elif [ $REPO = 1 ]; then
  echo "WARNING: no repository key ($KEYRING): the package does NOT set up the OctoMX APT repository"
else
  echo "repository: left out (--no-repo)"
fi

# ---- Depends
ELFS=$(cd "$S/opt/octomx" && find . -type f -printf '%P\n' | sort | while IFS= read -r f; do
  if [ "$(head -c4 "$f" | od -An -c | tr -d ' ')" = '177ELF' ]; then echo "$f"; fi; done)
NEEDED=$(cd "$S/opt/octomx" && for f in $ELFS; do readelf -d "$f" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; done | sort -u)
BUNDLED=$(cd "$S/opt/octomx" && find lib -maxdepth 1 -printf '%f\n' | sort -u)
SYSTEM=$(comm -23 <(echo "$NEEDED") <(echo "$BUNDLED"))
SYSTEM="$SYSTEM $(sed -n 's/^\(dlopen:[^ ]*\).*/\1/p' "$F/depends.txt")"
deps=()
for so in $SYSTEM; do
  p=$(awk -v s="$so" '$1==s {sub(/^[^ ]+ +/, ""); print; exit}' "$F/depends.txt")
  [ -n "$p" ] || die "$so is needed outside the bundle but not in tools/release/files/deb/depends.txt (find its package: dpkg -S)"
  echo "depends: $so -> $p"
  deps+=("$p")
done
GLIBC=$(cd "$S/opt/octomx" && for f in $ELFS; do objdump -T "$f" 2>/dev/null; done | grep -oE 'GLIBC_[0-9]+\.[0-9]+(\.[0-9]+)?' | sed 's/GLIBC_//' | sort -uV | tail -n1)
CXX=$(cd "$S/opt/octomx" && for f in $ELFS; do objdump -T "$f" 2>/dev/null; done | grep -oE '(GLIBCXX_3\.4\.[0-9]+|CXXABI_1\.3\.[0-9]+)' | sort -uV)
# the GCC release whose libstdc++ brought each symbol version (libstdc++ manual, ABI history)
GCCS=$(for v in $CXX; do
  case "$v" in
    GLIBCXX_3.4.[0-9]|GLIBCXX_3.4.[12][0-9]|GLIBCXX_3.4.3[01]|CXXABI_1.3.[0-9]|CXXABI_1.3.1[0-4]) echo 13 ;;   # up to GCC 13.1
    GLIBCXX_3.4.32) echo 13.2 ;;
    GLIBCXX_3.4.33|CXXABI_1.3.15) echo 14 ;;
    GLIBCXX_3.4.34|CXXABI_1.3.16) echo 15 ;;
    *) echo "unknown:$v" ;;
  esac; done)
! grep -q unknown <<<"$GCCS" || die "unknown libstdc++ symbol version $(grep -m1 unknown <<<"$GCCS"): add it to the table in pack-deb.sh"
STDCXX=$(sort -V <<<"$GCCS" | tail -n1)
[ -n "$GLIBC" ] && [ -n "$STDCXX" ] || die "cannot read the glibc / libstdc++ floor"
DEPENDS=$(printf '%s\n' "${deps[@]}" | sort -u | sed -e "s/^libc6\$/libc6 (>= $GLIBC)/" -e "s/^libstdc++6\$/libstdc++6 (>= $STDCXX)/" | paste -sd, | sed 's/,/, /g')
DEPENDS="$DEPENDS, ca-certificates"
echo "floor: GLIBC_$GLIBC, libstdc++ of GCC $STDCXX ($(grep GLIBCXX <<<"$CXX" | tail -n1), $(grep CXXABI <<<"$CXX" | tail -n1))"

# ---- control files
for c in "${CONFFILES[@]}"; do echo "$c"; done > "$S/DEBIAN/conffiles"
[ -s "$S/DEBIAN/conffiles" ] || rm -f "$S/DEBIAN/conffiles"
(cd "$S" && find . -type f ! -path './DEBIAN/*' ! -path './etc/*' -printf '%P\n' | sort | xargs -d '\n' md5sum) > "$S/DEBIAN/md5sums"
# Installed-Size in KiB as dpkg-gencontrol counts it: each file rounded up, 1 per directory and link
ISIZE=$(cd "$S" && find . ! -path './DEBIAN*' ! -path . \( -type f -printf '%s\n' -o -printf '1024\n' \) | awk '{t += int(($1 + 1023) / 1024)} END {print t}')
DESC_REPO=""
[ ${#CONFFILES[@]} -gt 0 ] && DESC_REPO="
 .
 It also adds the OctoMX package repository (https://octomx.com/apt), so that
 apt upgrade installs new versions: /etc/apt/sources.list.d/octomx.sources,
 which holds the repository's key, and /etc/apt/preferences.d/octomx.pref,
 which lets that repository give nothing but the octomx package. To turn the
 repository off, set \"Enabled: no\" in octomx.sources (updates of the package
 keep that change)."
cat > "$S/DEBIAN/control" <<EOF
Package: octomx
Version: $DEBV
Architecture: amd64
Maintainer: $MAINT
Installed-Size: $ISIZE
Depends: $DEPENDS
Recommends: xdg-utils
Section: net
Priority: optional
Homepage: https://octomx.com/
Description: file sharing on BitTorrent, eD2k/Kad, Gnutella and its own network
 OctoMX is a file-sharing client with the classic interface of the 90s clients
 (search, transfers, chat rooms, hotlist). One search asks every network, one
 download can take its blocks from several networks at once, and every block is
 verified before it is kept.
 .
 This package installs the OctoMX release for Linux under /opt/octomx (with its
 own Qt), the octomx command, the menu entry and the handlers for magnet: and
 ed2k:// links and .torrent files (each user chooses whether OctoMX opens them),
 and the file type of OctoMX themes (.octotheme), which OctoMX opens.
 OctoMX tells you about new versions and leaves installing them to apt.$DESC_REPO
EOF

# ---- normalise and build
find "$S" -type d -exec chmod 0755 {} +
find "$S" -type f -perm /111 -exec chmod 0755 {} +
find "$S" -type f ! -perm /111 -exec chmod 0644 {} +
find "$S" -depth -exec touch -h -d "@$SDE" {} +
mkdir -p "$OUTDIR"
rm -f "$OUTDIR/$DEB"
dpkg-deb --root-owner-group -Zxz -z9 --threads-max=1 --build "$S" "$OUTDIR/$DEB" > "$WORK/dpkg-deb.log" 2>&1 \
  || { cat "$WORK/dpkg-deb.log" >&2; die "dpkg-deb failed"; }
grep -i warn "$WORK/dpkg-deb.log" >&2 && die "dpkg-deb warned (see above)"

# ---- check what was built: the bundle unpacked again is byte for byte the bundle
X=$WORK/x
dpkg-deb -x "$OUTDIR/$DEB" "$X"
check_tree "$X/opt/octomx"
diff -r "$BUNDLE" "$X/opt/octomx" | grep -v '^Only in .*/opt/octomx: system-package.txt$' | head -n3 | grep . && die "the packaged bundle differs from $BUNDLE"
[ "$(readlink "$X/usr/bin/octomx")" = /opt/octomx/octomx ] || die "/usr/bin/octomx"
dpkg-deb -c "$OUTDIR/$DEB" | awk '$2 != "root/root" {print; bad=1} END {exit bad}' || die "a file is not owned by root"
echo "deb: $OUTDIR/$DEB $(du -h "$OUTDIR/$DEB" | cut -f1), version $DEBV, $(dpkg-deb -c "$OUTDIR/$DEB" | wc -l) entries, sha256 $(sha256sum "$OUTDIR/$DEB" | cut -c1-16)..."
echo "Depends: $DEPENDS"

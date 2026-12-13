#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tests/deb/debian-base.sh <release 12|13> <dir>
# [pkg-2] A Debian base system for tests/deb/apt-proof.sh and tests/deb/lintian.sh, without root and
# without mmdebstrap or debootstrap: the official "nocloud" disk image of Debian's cloud team
# (https://cloud.debian.org/images/cloud/<codename>/latest/, its SHA512SUMS checked; that file is not
# signed, so the download is trusted as far as https to cloud.debian.org), its root filesystem copied
# out with debugfs (e2fsprogs) as the calling user. Device nodes and file owners are not copied (only
# the caller exists in the user namespace of tests/deb/chroot.sh, where the copy runs as root); apt
# inside checks everything it fetches with the image's own debian-archive-keyring.
#
#   <dir>  under build/; becomes the base system, <dir>.img keeps the image and its checksums
# Needs: curl, tar, xz, sfdisk, debugfs (/usr/sbin), python3. About 1 GB for the image, 0.6 GB for the root.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
[ $# = 2 ] || { sed -n 3,13p "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
case "$1" in 12) CODE=bookworm ;; 13) CODE=trixie ;; *) echo "release 12 or 13" >&2; exit 2 ;; esac
D=$(realpath -m "$2")
case "$D" in "$ROOT"/build/*) ;; *) echo "the base system must be under $ROOT/build" >&2; exit 2 ;; esac
[ ! -e "$D" ] || { echo "$D exists: remove it first" >&2; exit 2; }
DEBUGFS=$(command -v debugfs || echo /usr/sbin/debugfs)
IMG=$D.img; mkdir -p "$IMG"
NAME=debian-$1-nocloud-amd64.tar.xz
URL=https://cloud.debian.org/images/cloud/$CODE/latest
[ -f "$IMG/SHA512SUMS" ] || curl -fsSL --proto '=https' -o "$IMG/SHA512SUMS" "$URL/SHA512SUMS"
[ -f "$IMG/$NAME" ] || curl -fL --proto '=https' -o "$IMG/$NAME" "$URL/$NAME"
(cd "$IMG" && grep " $NAME\$" SHA512SUMS | sha512sum -c -) || { echo "checksum of $NAME does not match" >&2; exit 1; }
(cd "$IMG" && rm -f disk.raw && tar -xJSf "$NAME" disk.raw)
# the root partition: the Linux root (x86-64) type of the GPT
START=$(sfdisk -J "$IMG/disk.raw" | python3 -I -c 'import json,sys
t = json.load(sys.stdin)["partitiontable"]
print([p["start"] for p in t["partitions"] if p["type"] == "4F68BCE3-E8CD-4DB1-96E7-FBCAF984B709"][0] * t.get("sectorsize", 512))')
mkdir -p "$D"
# "Operation not permitted while changing ownership" for every file: expected (not root)
"$DEBUGFS" -R "rdump / $D" "$IMG/disk.raw?offset=$START" > "$IMG/rdump.log" 2>&1
rm -f "$IMG/disk.raw"
[ -x "$D/usr/bin/apt-get" ] || { echo "no apt in $D (see $IMG/rdump.log)" >&2; exit 1; }
# the image's resolv.conf points to systemd-resolved, which does not run in the chroot
rm -f "$D/etc/resolv.conf"; : > "$D/etc/resolv.conf"
echo "debian-base: $D, $(. "$D/etc/os-release" && echo "$PRETTY_NAME"), $(du -sh "$D" | cut -f1)"

#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tests/deb/lintian.sh <base root> <octomx .deb> [<work dir>]
# [pkg-2] Runs Debian's lintian on the package inside a base system (no root, tests/deb/chroot.sh) and
# fails on every error or warning that is neither fixed nor overridden. The overrides travel in the
# package (/usr/share/lintian/overrides/octomx, from tools/release/files/deb/lintian-overrides), each
# with the reason why the tag does not apply to a package outside the distributions.
#
#   <base root>  a Debian (or Ubuntu) base system under build/, e.g. made by tests/deb/debian-base.sh 13;
#                lintian is installed in it with apt when it is missing (that needs the internet, the
#                base system's own sources)
#   <work dir>   under build/, default <base root>.lintian: lintian.txt, everything lintian said
#
# Fails (exit 1) on: an E: or W: line (not overridden); an override that matched nothing (lintian's
# unused-override and mismatched-override tags), so the override file cannot rot. Counts the I:
# (info), P: (pedantic), X: (experimental) and O: (overridden) tags and prints them by name.
set -uo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
[ $# -ge 2 ] && [ $# -le 3 ] || { sed -n 3,15p "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
R=$(realpath "$1"); DEB=$(realpath "$2"); W=$(realpath -m "${3:-$R.lintian}")
case "$R" in "$ROOT"/build/*) ;; *) echo "the base system must be under $ROOT/build" >&2; exit 2 ;; esac
case "$W" in "$ROOT"/build/*) ;; *) echo "the work dir must be under $ROOT/build" >&2; exit 2 ;; esac
[ -f "$DEB" ] || { echo "no $DEB" >&2; exit 2; }
mkdir -p "$W"
if [ ! -x "$R/usr/bin/lintian" ]; then
  # as tests/deb/apt-proof.sh: only uid 0 exists in the namespace (apt downloads as root, the chown of
  # maintainer scripts to other owners is let pass), the host's resolver for the download
  printf 'APT::Sandbox::User "root";\n' > "$R/etc/apt/apt.conf.d/99apt-proof"
  for t in chown chgrp; do
    printf '#!/bin/sh\n# lintian.sh shim (user namespace with uid 0 only)\n/usr/bin/%s "$@" 2>/dev/null || true\n' $t > "$R/usr/local/sbin/$t"
    chmod 755 "$R/usr/local/sbin/$t"
  done
  [ -s "$R/etc/resolv.conf" ] || { rm -f "$R/etc/resolv.conf"; cat /etc/resolv.conf > "$R/etc/resolv.conf"; }
  echo "== installing lintian in $R (apt, the base system's own sources)"
  "$HERE/chroot.sh" "$R" apt-get update > "$W/install.log" 2>&1 &&
  "$HERE/chroot.sh" "$R" apt-get install -y --no-install-recommends lintian >> "$W/install.log" 2>&1 \
    || { tail "$W/install.log"; exit 1; }
fi
VER=$("$HERE/chroot.sh" "$R" lintian --version 2>/dev/null)
OS=$(. "$R/etc/os-release" 2>/dev/null && echo "$PRETTY_NAME")
cp "$DEB" "$R/root/lintian-check.deb"
# every tag (info, pedantic, experimental, the overridden ones), each occurrence, with its explanation
"$HERE/chroot.sh" "$R" lintian --info --display-info --pedantic --display-experimental --show-overrides \
  --tag-display-limit 0 /root/lintian-check.deb > "$W/lintian.txt" 2>&1
rc=$?
rm -f "$R/root/lintian-check.deb"
grep -qE '^[EWIPXO]: ' "$W/lintian.txt" || [ $rc = 0 ] || { echo "lintian failed (exit $rc):"; tail "$W/lintian.txt"; exit 1; }
echo "$VER on $OS: $(basename "$DEB") ($(dpkg-deb -f "$DEB" Version))"
count() { grep -E "^$1: " "$W/lintian.txt" | awk '{print $3}' | sort | uniq -c | sort -k1,1nr -k2 | sed "s/^/   $1 /"; }
for k in I P X O; do count $k; done
BAD=$(grep -E '^[EW]: ' "$W/lintian.txt")
STALE=$(grep -E '^[A-Z]: [^ ]+: (unused-override|mismatched-override) ' "$W/lintian.txt")
N=0
if [ -n "$BAD" ]; then
  echo "FAIL errors and warnings neither fixed nor overridden (tools/release/files/deb/lintian-overrides):"
  sed 's/^/   /' <<<"$BAD"; N=$((N + $(wc -l <<<"$BAD")))
fi
if [ -n "$STALE" ]; then
  echo "FAIL overrides that match nothing (remove them from tools/release/files/deb/lintian-overrides):"
  sed 's/^/   /' <<<"$STALE"; N=$((N + $(wc -l <<<"$STALE")))
fi
echo "lintian: $(grep -cE '^E: ' "$W/lintian.txt") errors, $(grep -cE '^W: ' "$W/lintian.txt") warnings," \
  "$(grep -cE '^I: ' "$W/lintian.txt") info, $(grep -cE '^P: ' "$W/lintian.txt") pedantic," \
  "$(grep -cE '^X: ' "$W/lintian.txt") experimental, $(grep -cE '^O: ' "$W/lintian.txt") overridden (all of it: $W/lintian.txt)"
[ $N = 0 ] && echo "PASS lintian" || exit 1

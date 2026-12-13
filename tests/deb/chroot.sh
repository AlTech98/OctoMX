#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tests/deb/chroot.sh <base system> <command...>
# [pkg-1] Runs a command as "root" in an unpacked base system (Ubuntu / Debian) without root rights:
# a user namespace that maps the caller to root (unshare -r), a private mount and PID namespace,
# the host's /dev bound in, a fresh /proc, then chroot. Only the caller's own user id exists in
# there, so apt runs its downloads as root (APT::Sandbox::User "root", set by tests/deb/apt-proof.sh).
# Nothing outside the base system folder is changed; the mounts vanish with the namespace.
set -euo pipefail
[ $# -ge 2 ] || { sed -n 3,7p "$0" >&2; exit 2; }
R=$(realpath "$1"); shift
[ -x "$R/usr/bin/apt-get" ] || { echo "chroot.sh: $R is not a base system with apt" >&2; exit 1; }
exec unshare --map-root-user --mount --pid --fork --mount-proc="$R/proc" \
  /bin/sh -c 'R=$1; shift
    mount --rbind /dev "$R/dev" || exit 1
    exec chroot "$R" /usr/bin/env -i HOME=/root PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin TERM=dumb LANG=C.UTF-8 \
      DEBIAN_FRONTEND=noninteractive "$@"' sh "$R" "$@"
